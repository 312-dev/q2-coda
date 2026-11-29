#!/usr/bin/env python3
"""q2gate (gate/q2gate.c, docs/gate.md) built for this machine against stand-ins for q2sysd, q2netd, q2btd and q2playd:
q2ui's pipe's lines turned into each service's words, and the three files q2ui reads (the status row's and Control
Center's states, Wi-Fi's networks, Bluetooth's devices) in demo's gate's formats. Run it as python3 test/gate.py
(pytest). Q2GATE_SOURCE builds another copy of q2gate.c, to show a broken one fails here."""
import fcntl
import os
import pathlib
import signal
import socket
import struct
import subprocess
import termios
import threading
import time

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE = pathlib.Path(os.environ.get('Q2GATE_SOURCE') or ROOT/'gate/q2gate.c')


@pytest.fixture(scope='session')
def binary(tmp_path_factory):
    return compile_q2gate(tmp_path_factory.mktemp('gate'))


def compile_q2gate(out):
    """q2gate from SOURCE into the folder out (test/loglines.py builds it here too)"""
    src = out/'q2gate.c'
    src.write_bytes(SOURCE.read_bytes())
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(ROOT/'ini'), '-o', str(out/'q2gate'), str(src), '-pthread'], check=True)
    return out/'q2gate'


class Service:
    """a service's socket: greets with its version, answers each command from answers (a line or lines; ok when not
    there) and keeps the commands"""
    def __init__(self, root, name, version, answers=None):
        self.version, self.answers, self.lines = version, dict(answers or {}), []
        (root/'run/vamp').mkdir(parents=True, exist_ok=True)
        self.s = socket.socket(socket.AF_UNIX)
        self.s.bind(str(root/f'run/vamp/{name}.sock'))
        self.s.listen(8)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            try:
                c, _ = self.s.accept()
            except OSError:
                return
            threading.Thread(target=self.one, args=(c,), daemon=True).start()

    def one(self, c):
        f = c.makefile('rw')
        try:
            for line in f:
                line = line.rstrip('\n')
                if line == self.version:
                    f.write(f'{self.version} ok\n')
                else:
                    self.lines.append(line)
                    f.write(self.answers.get(line, 'ok') + '\n')
                f.flush()
        except OSError:
            pass
        c.close()

    def asked(self):
        return [l for l in self.lines if l not in ('status', 'jack', 'battery', 'now', 'output', 'eq', 'devices', 'networks')]


CONFIG = '[SYSSET]\nTIME24H=0\nLIGHTNESS=60\n[PLAYSET]\nMAXVOLUME=80\n[Q2POD]\nCARREMOTE=1\nSMARTWIFI=1\nUSBPICK=2\nLIGHTNESS=10\n'  # a key read from its own section
HOME_AP = ('ap ssid=Home signal=-60 secure=1\nap ssid=Caf%C3%A9 signal=-78 secure=0\nap ssid=Far signal=-90 secure=1\n'
           'ap ssid=Near signal=-68 secure=1\nap ssid=Back\\slash signal=-82 secure=1\nok')


@pytest.fixture(scope='session')
def slow_binary(tmp_path_factory):
    """q2gate with ASK_HOOK: 300 ms between naming a service's socket and connecting, so a thread's exchange overlaps
    the main thread's tick (which names files through path() many times) every time"""
    out = tmp_path_factory.mktemp('gate-slow')
    src = out/'q2gate.c'
    src.write_bytes(SOURCE.read_bytes())
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2', '-I', str(ROOT/'ini'), '-DASK_HOOK()=usleep(300000)', '-o', str(out/'q2gate'),
                    str(src), '-pthread'], check=True)
    return out/'q2gate'


@pytest.fixture
def gate(request, binary, tmp_path):
    if getattr(request, 'param', None) == 'slow':
        binary = request.getfixturevalue('slow_binary')
    root = tmp_path
    s = stand_ins(root)
    p = subprocess.Popen([str(binary), '--root', str(root), '--sv', str(root/'sv')], stderr=subprocess.PIPE, text=True)
    end = time.monotonic() + 5
    while not (root/'run/vamp/ui.ctl').exists() and time.monotonic() < end:
        time.sleep(0.02)
    ctl = os.open(root/'run/vamp/ui.ctl', os.O_WRONLY | os.O_NONBLOCK)
    yield root, s, ctl
    os.close(ctl)
    p.terminate()
    assert p.wait(5) in (0, -15)


def stand_ins(root):
    """the tree q2gate runs in: config.ini, the four services' stand-ins (returned by name), the zone table and sv"""
    (root/'mnt/data').mkdir(parents=True)
    (root/'tmp').mkdir()
    (root/'mnt/data/config.ini').write_text(CONFIG)
    s = {
        'sys': Service(root, 'sys', 'Q2SYS/1', {'jack': 'jack po=1 bal=0', 'battery': 'battery level=73 mv=3912 status=Charging cable=1'}),
        'net': Service(root, 'net', 'Q2NET/1', {'status': 'status state=connected ssid=Home ip=10.0.0.5 smart=1 held=0',
                                               'scan': HOME_AP, 'networks': 'network ssid=Home\nok'}),
        'bt': Service(root, 'bt', 'Q2BT/1', {
            'status': 'status power=1 state=connected device=AA:BB:CC:DD:EE:01 name=Buds kind=headphones codec=AAC battery=80 output=bluetooth',
            'devices': 'device addr=AA:BB:CC:DD:EE:09 name=Speaker kind=speaker paired=0 connected=0 battery=-1\n'
                       'device addr=AA:BB:CC:DD:EE:01 name=Buds%20Pro kind=headphones paired=1 connected=1 battery=80\n'
                       'device addr=AA:BB:CC:DD:EE:02 name=Car%0AKit kind=car paired=1 connected=0 battery=-1\nok'}),
        'play': Service(root, 'play', 'Q2PLAY/1', {'now': 'now title=A artist=B album=C state=1 pos=3 len=10 volume=37 id=1',
                                                  'output': 'output dac', 'eq': 'eq on=0 mode=off'}),
    }
    # the zone page's table (docs/sysd.md#the-clock), the image's own, which set timezone's range is read from
    (root/'usr/share/vamp').mkdir(parents=True)
    subprocess.run(['python3', str(ROOT/'tools/vampos.py'), 'zones', str(root/'usr/share/vamp/timezones')], check=True)
    # runit's sv, a stand-in that logs its arguments (localsend)
    sv = root/'sv'
    sv.write_text(f'#!/bin/sh\necho "$@" >> {root}/sv.log\n')
    sv.chmod(0o755)
    return s


def send(ctl, *lines):
    os.write(ctl, ''.join(l + '\n' for l in lines).encode())


def until(f, secs=4.0):
    end = time.monotonic() + secs
    while time.monotonic() < end:
        v = f()
        if v:
            return v
        time.sleep(0.05)
    return f()


def text(root, name):
    p = root/'tmp'/name
    return p.read_text() if p.exists() else ''


def config(root):
    return (root/'mnt/data/config.ini').read_text()


STATUS = ('out=wire\nbt=none\nbtbatt=-1\nrelay=none\nlock=0\nsync=0\nsyncpm=0\noffline=0\nnet=1\nclock24=0\n'
          'wifi=1\nbton=1\nbtbusy=0\nairplay=0\ncar=1\nsmart=1\neq=0\nusb=Transfer Files\ncable=1\nbright=60\nvol=37\nvolmax=80\n')


def test_the_status_file_has_the_status_row_s_and_control_center_s_states(gate):
    """status_row.c status_row_state and control_center.c q2ui_cc_state, in their order"""
    root, s, ctl = gate
    assert until(lambda: text(root, 'q2ui.status') == STATUS), text(root, 'q2ui.status')


def test_a_jack_on_bluetooth_is_no_wire_and_a_car_is_the_car_slot(gate):
    root, s, ctl = gate
    s['play'].answers['output'] = 'output bluetooth'
    s['bt'].answers['status'] = 'status power=1 state=connected device=A name=BMW kind=car codec=SBC battery=-1 output=bluetooth'
    assert until(lambda: 'out=other\nbt=car\nbtbatt=-1\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')
    s['bt'].answers['status'] = 'status power=0 state=off device= name= kind= codec= battery=-1 output=dac'
    assert until(lambda: 'bt=none\n' in text(root, 'q2ui.status') and 'bton=0\n' in text(root, 'q2ui.status'))


def test_bluetooth_s_slot_is_demo_s_none_idle_or_under_the_wire_and_the_rune_for_a_headset(gate):
    """status_row.c bt_slot: the wire's glyph alone while it plays there, nothing while Bluetooth is on and idle, the
    rune for a connected headset (no battery: btbatt -1), the car's glyph for a car"""
    root, s, ctl = gate
    s['play'].answers['output'] = 'output bluetooth'
    assert until(lambda: 'out=other\nbt=rune\nbtbatt=-1\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')
    s['bt'].answers['status'] = 'status power=1 state=on device= name= kind= codec= battery=-1 output=dac'
    assert until(lambda: 'bt=none\n' in text(root, 'q2ui.status') and 'bton=1\n' in text(root, 'q2ui.status')), \
        text(root, 'q2ui.status')
    s['bt'].answers['status'] = 'status power=1 state=connecting device=A name=Buds kind=headphones codec= battery=-1 output=dac'
    assert until(lambda: 'bt=connecting\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')


def test_the_switches_and_settings_are_set_as_demo_sets_them(gate):
    root, s, ctl = gate
    send(ctl, 'set wifi 0', 'set bt 1', 'set smart 0', 'set light 2', 'set motion 1', 'set home 1', 'set songartist 3',
         'set songlength 2', 'set night 2', 'set nightk 3100', 'set gapless 0', 'set xfade 1', 'set car 0', 'set bright 40',
         'set light 9', 'set eq 1')
    assert until(lambda: 'brightness 40' in s['sys'].asked())
    assert s['net'].asked() == ['off', 'smart off'] and s['bt'].asked() == ['power on'], (s['net'].asked(), s['bt'].asked())
    c = config(root)
    for line in ('LIGHT=2', 'REDUCEMOTION=1', 'HOME=1', 'SONGARTIST=3', 'SONGLENGTH=2', 'NIGHTSHIFT=2', 'NIGHTK=3100',
                 'GAPLESS=1', 'XFADE=1', 'CARREMOTE=0', 'SMARTWIFI=0', 'LIGHTNESS=40'):
        assert f'\n{line}\n' in c, (line, c)
    assert 'LIGHT=9' not in c, 'a value out of its range refused'
    assert s['play'].asked() == ['eq on'], s['play'].asked()  # the EQ circle: q2playd's (docs/playd.md#the-eq-switch)
    assert c.index('[PLAYSET]') < c.index('GAPLESS=1') < c.index('[Q2POD]'), 'in its own section, Smart Crossfade on turning it on'
    assert c.index('[IPOD]') < c.index('LIGHT=2'), 'a missing section added'


def test_the_battery_page_s_settings_are_written_where_q2sysd_and_q2playd_read_them(gate):
    """Settings > Battery (today's Power page, patch/nav/rows_settings.c ringnav_powermanager): Charge Limit ([Q2POD]
    CHARGELIMIT 0 or 1), stock's Auto Standby ([SYSSET] STANDBYMODE 0 or 1) and Auto Power Off (SAVEPOWERMODE 0 to 4),
    which q2sysd reads again at a change of config.ini, and In-Vehicle Mode ([SYSSET] CARMODE), q2playd's kept queue's"""
    root, s, ctl = gate
    send(ctl, 'set chargelimit 1', 'set standby 1', 'set autooff 4', 'set carmode 1', 'set standbylimit 3', 'set dacharge 0',
         'set standbylimit 4', 'set dacharge 2', 'set chargelimit 2', 'set standby 2', 'set autooff 5', 'set autooff -1', 'set carmode 2')
    assert until(lambda: '\nCARMODE=1\n' in config(root)), config(root)
    time.sleep(0.3)
    c = config(root)
    for line in ('CHARGELIMIT=1', 'STANDBYMODE=1', 'SAVEPOWERMODE=4', 'CARMODE=1', 'STANDBYLIMIT=3', 'USBDAC_CHARGE=0', 'DACCHARGEOWN=1'):
        assert f'\n{line}\n' in c, (line, c)
    assert c.index('[Q2POD]') < c.index('CHARGELIMIT=1'), 'in its own section'
    assert c.index('[SYSSET]') < c.index('STANDBYMODE=1') < c.index('[PLAYSET]'), 'stock\'s keys in stock\'s section'
    assert c.index('[PLAYSET]') < c.index('USBDAC_CHARGE=0') < c.index('[Q2POD]')
    for bad in ('USBDAC_CHARGE=2', 'STANDBYLIMIT=4', 'CHARGELIMIT=2', 'STANDBYMODE=2', 'SAVEPOWERMODE=5', 'SAVEPOWERMODE=-1', 'CARMODE=2'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)


def test_the_playback_page_s_settings_are_written_where_q2playd_reads_them(gate):
    """Settings > Playback (patch/nav/rows_settings.c ringnav_audioset): Play Mode ([PLAYSET] PLAYMODE 0 to 3, stock's
    page), Memory Playback (MEMORYPLAY 0 Off, 1 Track, 2 Location), Resume Songs ([Q2POD] RESUMEMIN 0 or 20 to 120 in
    fives), Mono Audio and Swap L/R ([Q2POD] MONO, SWAPLR), Max Volume ([PLAYSET] MAXVOLUME 0 to 100) and Default
    Volume's switch and level (BOOTVOLFLAG, BOOTVOLUME 0 to 100), each q2playd's to read again; a value out of range
    refused"""
    root, s, ctl = gate
    send(ctl, 'set playmode 2', 'set memplay 2', 'set resumemin 45', 'set mono 1', 'set swaplr 1', 'set maxvol 65',
         'set bootvol 1', 'set bootlevel 20',
         'set playmode 4', 'set playmode -1', 'set memplay 3', 'set resumemin 15', 'set resumemin 125', 'set resumemin 22',
         'set mono 2', 'set swaplr -1', 'set maxvol 101', 'set maxvol -1', 'set bootvol 2', 'set bootlevel 101')
    assert until(lambda: '\nBOOTVOLUME=20\n' in config(root)), config(root)
    time.sleep(0.3)
    c, keys, sec = config(root), {}, ''
    for l in c.splitlines():
        sec = l.strip('[]') if l.startswith('[') else sec
        if '=' in l:
            keys.setdefault(f'{sec}.{l.split("=")[0]}', []).append(l.split('=', 1)[1])
    want = {'PLAYSET.PLAYMODE': ['2'], 'PLAYSET.MEMORYPLAY': ['2'], 'Q2POD.RESUMEMIN': ['45'], 'Q2POD.MONO': ['1'],
            'Q2POD.SWAPLR': ['1'], 'PLAYSET.MAXVOLUME': ['65'], 'PLAYSET.BOOTVOLFLAG': ['1'], 'PLAYSET.BOOTVOLUME': ['20']}
    assert {k: keys.get(k) for k in want} == want, c
    assert not {'Q2POD.MAXVOLUME', 'PLAYSET.MONO', 'PLAYSET.RESUMEMIN'} & set(keys), ('each in its own section', c)
    for bad in ('PLAYMODE=4', 'PLAYMODE=-1', 'MEMORYPLAY=3', 'RESUMEMIN=15', 'RESUMEMIN=125', 'RESUMEMIN=22', 'MONO=2',
                'SWAPLR=-1', 'MAXVOLUME=101', 'MAXVOLUME=-1', 'BOOTVOLFLAG=2', 'BOOTVOLUME=101'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)
    send(ctl, 'set resumemin 0')
    assert until(lambda: '\nRESUMEMIN=0\n' in config(root)), 'Off'


def test_replaygain_and_dsd_output_are_written_as_stock_s_pages_write_them(gate):
    """config_replaygain and config_dsdoutputmode: [PLAYSET] REPLAYGAIN (0 Off, 1 Song, 2 Album) and DSDMODE (0 D2P,
    1 DoP, 2 Native), each page's three rows; a value out of range refused with nothing written, and every other byte
    of config.ini kept"""
    root, s, ctl = gate
    send(ctl, 'set replaygain 3', 'set replaygain -1', 'set dsdmode 3', 'set dsdmode -1', 'set maxvol 80')
    time.sleep(0.5)
    assert config(root) == CONFIG, 'out of range: nothing written'
    send(ctl, 'set replaygain 2', 'set dsdmode 1')
    assert until(lambda: '\nDSDMODE=1\n' in config(root)), config(root)
    assert config(root) == CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nDSDMODE=1\nREPLAYGAIN=2\n'), config(root)
    send(ctl, 'set replaygain 0', 'set dsdmode 2')
    assert until(lambda: '\nDSDMODE=2\n' in config(root)), config(root)
    assert config(root) == CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nDSDMODE=2\nREPLAYGAIN=0\n'), 'changed in place'


def test_balance_gain_and_filters_are_written_as_stock_s_pages_write_them(gate):
    """config_balance, config_gainmode and config_filtermode: [PLAYSET] BALANCE (-10 to 10, the page's slider), GAIN
    (0 Low, 1 High, taken only while the music goes to the DAC, as stock's row) and FILTER (0 to 3, the page's four
    rows); a value out of range refused with nothing written, and every other byte of config.ini kept"""
    root, s, ctl = gate
    send(ctl, 'set balance 11', 'set balance -11', 'set gain 2', 'set gain -1', 'set filter 4', 'set filter -1')
    time.sleep(0.5)
    assert config(root) == CONFIG, 'out of range: nothing written'
    send(ctl, 'set balance -10', 'set gain 1', 'set filter 3')
    assert until(lambda: '\nFILTER=3\n' in config(root)), config(root)
    assert config(root) == CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nFILTER=3\nGAIN=1\nBALANCE=-10\n'), config(root)
    send(ctl, 'set balance 10', 'set filter 0')
    assert until(lambda: '\nFILTER=0\n' in config(root)), config(root)
    assert config(root) == CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nFILTER=0\nGAIN=1\nBALANCE=10\n'), 'changed in place'
    s['play'].answers['output'] = 'output bluetooth'
    send(ctl, 'set gain 0', 'set filter 2')
    assert until(lambda: '\nFILTER=2\n' in config(root)), config(root)
    assert '\nGAIN=1\n' in config(root), 'Gain off the DAC: nothing written'
    s['play'].answers['output'] = 'output dac'
    send(ctl, 'set gain 0')
    assert until(lambda: '\nGAIN=0\n' in config(root)), config(root)


def test_smart_crossfade_on_turns_gapless_on_and_off_leaves_it(gate):
    """crossfade.c xfade_set: XFADE written, and on with Gapless off GAPLESS=1 too; off leaves Gapless as it is"""
    root, s, ctl = gate
    send(ctl, 'set gapless 0', 'set xfade 1')
    assert until(lambda: '\nXFADE=1\n' in config(root) and '\nGAPLESS=1\n' in config(root)), config(root)
    send(ctl, 'set xfade 0')
    assert until(lambda: '\nXFADE=0\n' in config(root)), config(root)
    assert '\nGAPLESS=1\n' in config(root), 'off leaves Gapless'


def test_the_controls_page_s_settings_are_written_as_the_payload_writes_them(gate):
    """Settings > Controls (patch/nav/settings_display.c, DISPLAY_CONTROLS): Wake ([Q2POD] WAKEDOUBLE), Buttons Lock as
    rows_settings.c lock_set saves it ([SYSSET] LOCKMODE 2 then LOCKFLAG), the Clicker's four values as clicker.c
    clicker_step saves them (Off is [SYSSET] KEYTONE 0 with [IPOD] CLICKER left; Speaker, Headphones and Both are
    KEYTONE 1 with CLICKER 1, 2 and 0) and Wheel Sensitivity ([Q2POD] WHEELSENSITIVITY, 10 to 200 in tens)"""
    root, s, ctl = gate
    send(ctl, 'set wake 1', 'set lock 1', 'set clicker 2', 'set wheel 150',
         'set wake 2', 'set lock 2', 'set clicker 4', 'set clicker -1', 'set wheel 155', 'set wheel 0', 'set wheel 210')
    assert until(lambda: '\nWHEELSENSITIVITY=150\n' in config(root)), config(root)
    time.sleep(0.3)
    c = config(root)
    for line in ('WAKEDOUBLE=1', 'LOCKMODE=2', 'LOCKFLAG=1', 'KEYTONE=1', 'CLICKER=2', 'WHEELSENSITIVITY=150'):
        assert f'\n{line}\n' in c, (line, c)
    assert c.index('[SYSSET]') < c.index('LOCKFLAG=1') < c.index('[PLAYSET]') and c.index('[IPOD]') < c.index('CLICKER=2')
    for bad in ('WAKEDOUBLE=2', 'LOCKFLAG=2', 'WHEELSENSITIVITY=155', 'WHEELSENSITIVITY=0', 'WHEELSENSITIVITY=210'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)
    send(ctl, 'set clicker 0')
    assert until(lambda: '\nKEYTONE=0\n' in config(root)) and '\nCLICKER=2\n' in config(root), 'Off: Key Tone off, the output kept'
    send(ctl, 'set clicker 3')
    assert until(lambda: '\nKEYTONE=1\n' in config(root) and '\nCLICKER=0\n' in config(root)), 'Both: CLICKER 0'
    send(ctl, 'set clicker 1')
    assert until(lambda: '\nCLICKER=1\n' in config(root)), 'Speaker: CLICKER 1'
    send(ctl, 'set lock 0')
    assert until(lambda: '\nLOCKFLAG=0\n' in config(root)) and '\nLOCKMODE=2\n' in config(root), 'Off leaves the mode'


def offered_accents():
    """OLED_ACCENT's values the theme offers: the ACCENTS rows' count, then its colorSchemes accents in order
    (assets/themes/oled/theme.xml: Blue 10, Arterial 11)"""
    import re
    import sys
    sys.path.insert(0, str(ROOT/'tools'))
    import theme
    xml = (ROOT/'assets/themes/oled/theme.xml').read_text()
    names = re.search(r'<colorSchemes accents="([^"]+)"', xml)[1].split()
    return [len(theme.ACCENT_NAMES) + i for i in range(len(names))]


def test_the_display_page_s_rest_is_written_where_its_readers_read_it(gate):
    """Settings > Display's rows past Brightness, Light Mode and the rest (patch/nav/settings_display.c ringnav_display):
    stock's Screen Off Time ([SYSSET] LIGHTTIME, its page's six rows 0 to 5), which q2sysd reads again within a second;
    Smart Awake ([IPOD] KEEPLIT), Appearance's Accent (OLED_ACCENT, the theme's values), Battery (BATTERY, the theme's
    icon 0 and percent 1) and Track Time (NPTIME), Enlarged Album Art ([PLAYSET] COVERMODE, stock's), and Cover Flow's
    Fast Navigation and Position ([Q2POD] BIGLIBRARY, CFPOSITION), q2ui's to read"""
    root, s, ctl = gate
    blue, arterial = offered_accents()
    send(ctl, 'set lighttime 3', 'set keeplit 0', f'set accent {blue}', 'set battery 1', 'set nptime 1', 'set covermode 1',
         'set biglib 1', 'set cfposition 1',
         'set lighttime 6', 'set lighttime -1', 'set keeplit 2', f'set accent {blue - 1}', f'set accent {arterial + 1}',
         'set battery 2', 'set nptime 2', 'set covermode 2', 'set biglib 2', 'set cfposition 2')
    assert until(lambda: '\nCFPOSITION=1\n' in config(root)), config(root)
    time.sleep(0.3)
    c = config(root)
    for line in ('LIGHTTIME=3', 'KEEPLIT=0', f'OLED_ACCENT={blue}', 'BATTERY=1', 'NPTIME=1', 'COVERMODE=1', 'BIGLIBRARY=1',
                 'CFPOSITION=1'):
        assert f'\n{line}\n' in c, (line, c)
    assert c.index('[SYSSET]') < c.index('LIGHTTIME=3') < c.index('[PLAYSET]') < c.index('COVERMODE=1') < c.index('[Q2POD]')
    assert c.index('[Q2POD]') < c.index('BIGLIBRARY=1') and c.index('[IPOD]') < c.index('KEEPLIT=0')
    for bad in ('LIGHTTIME=6', 'LIGHTTIME=-1', 'KEEPLIT=2', f'OLED_ACCENT={blue - 1}', f'OLED_ACCENT={arterial + 1}',
                'BATTERY=2', 'NPTIME=2', 'COVERMODE=2', 'BIGLIBRARY=2', 'CFPOSITION=2'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)
    send(ctl, f'set accent {arterial}')
    assert until(lambda: f'\nOLED_ACCENT={arterial}\n' in config(root))


def test_date_and_time_is_written_where_q2sysd_and_q2netd_read_it(gate):
    """General > Date & Time: stock's Set Time Automatically ([SYSSET] AUTOSYNCTIME, q2netd's), 24-Hour Time (TIME24H)
    and Time Zone (TIMEZONE, the zone page's index, q2sysd's; within the image's table), and today's Automatic Time Zone
    ([Q2POD] AUTOZONE), which a zone picked by hand turns off, as autozone.c autozone_off does"""
    root, s, ctl = gate
    zones = len((root/'usr/share/vamp/timezones').read_text().splitlines())
    send(ctl, 'set autozone 1', 'set autotime 0', 'set clock24 1')
    assert until(lambda: '\nTIME24H=1\n' in config(root) and '\nAUTOZONE=1\n' in config(root)), config(root)
    send(ctl, 'set timezone 38', f'set timezone {zones}', 'set timezone -1', 'set autotime 2', 'set clock24 2', 'set autozone 2')
    assert until(lambda: '\nTIMEZONE=38\n' in config(root)), config(root)
    time.sleep(0.3)
    c = config(root)
    for line in ('AUTOSYNCTIME=0', 'TIME24H=1', 'TIMEZONE=38', 'AUTOZONE=0'):
        assert f'\n{line}\n' in c, (line, c)
    assert c.index('[SYSSET]') < c.index('TIMEZONE=38') < c.index('[PLAYSET]') and c.index('[Q2POD]') < c.index('AUTOZONE=0')
    for bad in (f'TIMEZONE={zones}', 'TIMEZONE=-1', 'AUTOSYNCTIME=2', 'TIME24H=2', 'AUTOZONE=2'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)
    send(ctl, f'set timezone {zones - 1}')
    assert until(lambda: f'\nTIMEZONE={zones - 1}\n' in config(root)), 'the table\'s last zone, UTC'


def test_usb_s_row_is_the_pickers_setting_and_the_status_file_reads_it_back(gate):
    """General > USB, today's USB picker (patch/usb_ui.c usb_remember): [Q2POD] USBPICK 0 Automatic, 1 Charge Only,
    2 Transfer Files, 3 USB Audio, 4 USB Debugging, 5 Ask Every Time, which q2sysd follows (docs/sysd.md#the-cable);
    Transfer Files and USB Audio with stock's own [SYSSET] USBMODE (2 storage, 1 the DAC) as the picker saves it, the
    others leaving it; a value past the six refused; the status file's usb= the setting's name. With a cable in
    (Q2SYS/1 battery's cable=1) a mode picked is the cable's at once, as usb_pick_set's usb_switch makes it (usb dac,
    usb storage, usb adb for Charge Only and USB Debugging), Automatic and Ask Every Time the next cable's; with none,
    every pick is the next cable's"""
    root, s, ctl = gate
    usb = lambda: [l for l in s['sys'].asked() if l.startswith('usb')]  # noqa: E731
    send(ctl, 'set usbpick 3')
    assert until(lambda: '\nUSBPICK=3\n' in config(root) and '\nUSBMODE=1\n' in config(root)), config(root)
    assert until(lambda: '\nusb=USB Audio\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')
    send(ctl, 'set usbpick 2')
    assert until(lambda: '\nUSBPICK=2\n' in config(root) and '\nUSBMODE=2\n' in config(root)), config(root)
    send(ctl, 'set usbpick 6', 'set usbpick -1', 'set usbpick 1')
    assert until(lambda: '\nUSBPICK=1\n' in config(root)), config(root)
    assert until(lambda: '\nusb=Charge Only\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')
    time.sleep(0.3)
    c = config(root)
    assert '\nUSBMODE=2\n' in c, 'Charge Only leaves stock\'s mode'
    assert c.index('[SYSSET]') < c.index('USBMODE=2') < c.index('[PLAYSET]') and c.index('[Q2POD]') < c.index('USBPICK=1')
    for bad in ('USBPICK=6', 'USBPICK=-1'):
        assert f'\n{bad}\n' not in c, ('a value out of its range refused', bad)
    send(ctl, 'set usbpick 4', 'set usbpick 0', 'set usbpick 5')
    assert until(lambda: '\nUSBPICK=5\n' in config(root)), config(root)
    assert usb() == ['usb dac', 'usb storage', 'usb adb', 'usb adb'], usb()
    s['sys'].answers['battery'] = 'battery level=73 mv=3912 status=Discharging cable=0'
    send(ctl, 'set usbpick 2')
    assert until(lambda: '\nUSBPICK=2\n' in config(root)), config(root)
    time.sleep(0.3)
    assert usb() == ['usb dac', 'usb storage', 'usb adb', 'usb adb'], ('no cable: the next cable\'s', usb())


def test_the_sleep_timer_is_q2sysd_s_in_seconds_and_writes_nothing(gate):
    """Settings > Playback's Sleep Timer, stock's sleepshutdown_page: its hours and minutes as minutes, 0 off and 1 to
    1439 (23:59), sent as Q2SYS/1 sleep SECONDS or sleep off (docs/sysd.md#the-sleep-timer); stock keeps it in RAM, so
    config.ini is left as it was"""
    root, s, ctl = gate
    before = config(root)
    sleep = lambda: [l for l in s['sys'].asked() if l.startswith('sleep')]  # noqa: E731
    send(ctl, 'set sleep 30', 'set sleep 0', 'set sleep 1440', 'set sleep -1', 'set sleep 1439', 'set sleep 90')
    assert until(lambda: len(sleep()) >= 4), sleep()
    time.sleep(0.3)
    assert sleep() == ['sleep 1800', 'sleep off', 'sleep 86340', 'sleep 5400'], sleep()
    assert config(root) == before


def test_network_s_rows_are_dlna_s_switch_and_localsend_s_service(gate):
    """General > Network (patch/smart_wifi.c ringnav_netservice_row): stock's DLNA switch ([SYSSET] DLNA, which q2dlnad
    reads every 5 s) and Wi-Fi Transfer, today's LocalSend page, which starts q2send while it is open: the q2sendd
    service up and down (docs/vamp-os-services.md#localsend)"""
    root, s, ctl = gate
    send(ctl, 'set dlna 1', 'set dlna 2', 'localsend 1')
    assert until(lambda: (root/'sv.log').exists() and '\nDLNA=1\n' in config(root)), config(root)
    send(ctl, 'localsend 0', 'localsend 2', 'set dlna 0')
    assert until(lambda: '\nDLNA=0\n' in config(root))
    time.sleep(0.3)
    assert (root/'sv.log').read_text() == 'up /etc/sv/q2sendd\ndown /etc/sv/q2sendd\n'
    assert '\nDLNA=2\n' not in config(root) and config(root).index('[SYSSET]') < config(root).index('DLNA=0') < config(root).index('[PLAYSET]')


def peer(pid, name, created):
    """coda_rc.c crc_peers_save's record: id[8] ltk[32] name[32] created[4], little-endian"""
    return bytes.fromhex(pid) + b'\xaa' * 32 + name.encode().ljust(32, b'\0') + created.to_bytes(4, 'little')


def test_the_car_remote_page_reads_coda_rc_s_files_without_the_keys(gate):
    """Settings > Car Remote (patch/carremote_page.c cr_read, cr_howto_mode): /tmp/q2ui.car has the switch, Bluetooth's
    advertising, the pairing code, q2-iroh's id and relay, the Wi-Fi address, then each paired phone in the peers
    file's order with whether it is connected and by what, when it paired and was last connected; its key never"""
    root, s, ctl = gate
    (root/'mnt/data/coda-rc').mkdir(parents=True)
    a, b = '0102030405060708', 'a1b2c3d4e5f60718'
    (root/'mnt/data/coda-rc/peers').write_bytes(peer(a, 'Pixel', 1700000000) + peer(b, 'Car\nKit', 1700000100))
    (root/'mnt/data/coda-rc/seen').write_bytes(bytes.fromhex(b) + (1700000500).to_bytes(4, 'little'))
    (root/'tmp/coda-rc.online').write_bytes(bytes.fromhex(a) + b'\x01')
    (root/'tmp/coda-rc.ble').write_text('1\n')
    (root/'tmp/coda-rc.iroh').write_text('id ' + 'f' * 64 + '\nrelay https://relay.example/\n')
    want = ('on 1\nble 1\ncode -\niroh ' + 'f' * 64 + '\nrelay https://relay.example/\naddr 10.0.0.5\n'
            f'{a} 1 1 1700000000 0 Pixel\n{b} 0 0 1700000100 1700000500 Car\\nKit\n')
    assert until(lambda: text(root, 'q2ui.car') == want), text(root, 'q2ui.car')
    (root/'dev').mkdir()
    (root/'dev/urandom').write_bytes((4294000000).to_bytes(4, 'little') + (1234567).to_bytes(4, 'little'))
    send(ctl, 'carpair')
    assert until(lambda: (root/'tmp/coda-rc.qr').exists())
    code = (root/'tmp/coda-rc.qr').read_text()
    assert code == '234567\n', 'six digits, a draw past the last whole million taken again: ' + code
    assert until(lambda: f'\ncode {code[:6]}\n' in text(root, 'q2ui.car')), text(root, 'q2ui.car')
    os.unlink(root/'tmp/coda-rc.qr')  # the daemon spends it at a pairing (coda_rc.c crc_code_spent)
    assert until(lambda: (root/'tmp/coda-rc.qr').exists()), 'a new code while Pair a Phone is up'
    send(ctl, 'carpairend')
    assert until(lambda: not (root/'tmp/coda-rc.qr').exists()) and until(lambda: '\ncode -\n' in text(root, 'q2ui.car'))
    send(ctl, f'carrename {b} Road\\\\Trip', f'carforget {a}', 'carforget 00000000000000zz')
    assert until(lambda: (root/'mnt/data/coda-rc/peers').read_bytes() == peer(b, 'Road\\Trip', 1700000100))
    assert oct((root/'mnt/data/coda-rc/peers').stat().st_mode & 0o777) == '0o600', 'the keys stay the owner\'s'
    assert until(lambda: text(root, 'q2ui.car').endswith(f'\n{b} 0 0 1700000100 1700000500 Road\\\\Trip\n'))
    assert 'aa' * 4 not in text(root, 'q2ui.car')


def test_streaming_s_configuration_is_written_as_the_payload_writes_it(gate):
    """Streaming > Configuration (patch/stream_state.c ahead_step, patch/stream_config.c svc_toggle): Download Ahead,
    [Q2POD] AHEAD 0 to 3, which q2playd reads again (docs/playd.md#download-ahead); Show in Streaming, [Q2POD]
    STREAMHIDE, the hidden services' keys comma separated, one taken out or added as csv_toggle does (an upper-case
    fixed row's key or a card app's lower-case id), at most 200 bytes (SVC_LINE)"""
    root, s, ctl = gate
    send(ctl, 'set ahead 3', 'set ahead 4', 'streamhide TIDAL 1', 'streamhide navi 1', 'streamhide RADIO 1',
         'streamhide navi 1', 'streamhide TIDAL 0', 'streamhide bad,key 1', 'streamhide x 2')
    assert until(lambda: '\nSTREAMHIDE=navi,RADIO\n' in config(root)), config(root)
    c = config(root)
    assert '\nAHEAD=3\n' in c and 'AHEAD=4' not in c and c.index('[Q2POD]') < c.index('STREAMHIDE=')
    send(ctl, 'streamhide RADIO 0', 'streamhide navi 0')
    assert until(lambda: '\nSTREAMHIDE=\n' in config(root)), config(root)
    send(ctl, *[f'streamhide app{i:02d}xxxxxxxxxxxx 1' for i in range(12)])  # 17 bytes and a comma each: 11 fit in 200
    assert until(lambda: 'app10' in config(root))
    time.sleep(0.3)
    want = ','.join(f'app{i:02d}xxxxxxxxxxxx' for i in range(11))
    assert f'\nSTREAMHIDE={want}\n' in config(root), 'past 200 bytes: refused whole, no key cut short'


def test_a_setting_waits_for_the_lock_every_writer_of_config_ini_takes(gate):
    """config.ini.lock held, as q2btd or q2playd hold it while they write their own key (ini/q2ini.h,
    docs/vamp-os.md#user-data): q2gate's write waits for it, then reads the file as the holder left it"""
    root, s, ctl = gate
    lock = open(root/'mnt/data/config.ini.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX)
    send(ctl, 'set light 1')
    time.sleep(0.6)
    assert config(root) == CONFIG, 'not written while another writer holds the lock'
    (root/'mnt/data/config.ini').write_text(CONFIG.replace('[PLAYSET]\n', '[PLAYSET]\nVOLUME=55\n'))  # the holder's write
    lock.close()
    assert until(lambda: '\nLIGHT=1\n' in config(root)), config(root)
    assert '\nVOLUME=55\n' in config(root), "the holder's key kept: read after its rename"


def test_the_eq_slot_is_q2playd_s_switch(gate):
    """control_center.c q2ui_cc_state's eq: on while the 3EQ or PEQ plays (g_equalizer_flag), Q2PLAY/1 eq's on"""
    root, s, ctl = gate
    s['play'].answers['eq'] = 'eq on=1 mode=3eq'
    assert until(lambda: '\neq=1\n' in text(root, 'q2ui.status')), text(root, 'q2ui.status')
    send(ctl, 'set eq 0')
    assert until(lambda: 'eq off' in s['play'].asked()), s['play'].asked()


def test_a_search_lists_the_networks_the_joined_first_with_stock_s_levels(gate):
    """wifi_flows.c wifi_flows_networks: "scan N", then LEVEL (stock's steps from the signal) LOCK STATE NAME, the one
    joined first, a name's \\ and newline escaped"""
    root, s, ctl = gate
    send(ctl, 'scan')
    assert until(lambda: 'scan' in s['net'].asked())
    want = 'scan 0\n4 1 2 Home\n2 0 0 Café\n1 1 0 Far\n3 1 0 Near\n1 1 0 Back\\\\slash\n'  # -68 dBm 3, -82 1
    assert until(lambda: text(root, 'q2ui.wifi') == want), text(root, 'q2ui.wifi')


def test_join_saves_an_open_network_and_follows_it_to_connected(gate):
    root, s, ctl = gate
    send(ctl, 'scan')
    assert until(lambda: '0 0 Caf' in text(root, 'q2ui.wifi'))
    send(ctl, 'join Café')
    assert until(lambda: s['net'].asked()[1:] == ['add Caf\u00e9', 'wake']), s['net'].asked()
    assert until(lambda: '2 0 1 Café\n' in text(root, 'q2ui.wifi')), 'Connecting while it joins'
    s['net'].answers['status'] = 'status state=connected ssid=Caf%C3%A9 ip=10.0.0.9 smart=1 held=0'
    assert until(lambda: text(root, 'q2ui.wifi').startswith('scan 0\n2 0 2 Café\n')), text(root, 'q2ui.wifi')


def test_join_of_a_secured_network_not_saved_says_it_could_not(gate):
    """its password is typed on demo's kbwifipass_dialog, which VampOS has no page for yet"""
    root, s, ctl = gate
    send(ctl, 'scan')
    assert until(lambda: '1 1 0 Far' in text(root, 'q2ui.wifi'))
    send(ctl, 'join Far')
    assert until(lambda: '1 1 3 Far\n' in text(root, 'q2ui.wifi')), text(root, 'q2ui.wifi')
    assert not [l for l in s['net'].asked() if l.startswith('add')]


def test_the_devices_paired_first_and_btlink_does_what_the_row_click_does(gate):
    """bt_ui.c bt_q2ui_devices: "scan N", then PAIRED STATE MAC NAME, the paired first; btlink disconnects the
    connected one, connects a paired one and pairs a found one"""
    root, s, ctl = gate
    want = 'scan 0\n1 2 AA:BB:CC:DD:EE:01 Buds Pro\n1 0 AA:BB:CC:DD:EE:02 Car\\nKit\n0 0 AA:BB:CC:DD:EE:09 Speaker\n'
    assert until(lambda: text(root, 'q2ui.bt') == want), text(root, 'q2ui.bt')
    send(ctl, 'btscan')
    assert until(lambda: text(root, 'q2ui.bt').startswith('scan 1\n')) and 'scan' in s['bt'].asked()
    send(ctl, 'btlink AA:BB:CC:DD:EE:01', 'btlink AA:BB:CC:DD:EE:02', 'btlink AA:BB:CC:DD:EE:09', 'btforget AA:BB:CC:DD:EE:02',
         'btlink nonsense')
    assert until(lambda: len(s['bt'].asked()) >= 5)
    assert sorted(s['bt'].asked()[1:]) == ['connect AA:BB:CC:DD:EE:02', 'disconnect AA:BB:CC:DD:EE:01', 'forget AA:BB:CC:DD:EE:02',
                                          'pair AA:BB:CC:DD:EE:09'], s['bt'].asked()


@pytest.mark.parametrize('gate', ['slow'], indirect=True)
def test_a_link_s_thread_names_its_own_socket_while_the_main_thread_ticks(gate):
    """btlink's exchanges run on a thread while the main thread's tick writes the files: with 300 ms between naming the
    socket and connecting, a name in a buffer the tick also uses was another file's by then, the devices not read,
    and a paired device paired again in place of connected (eb0eae6a)"""
    root, s, ctl = gate
    for mac in ('AA:BB:CC:DD:EE:02', 'AA:BB:CC:DD:EE:01'):
        send(ctl, f'btlink {mac}')
        for _ in range(4):  # a line every 100 ms: a tick at once each, inside the thread's 300 ms
            time.sleep(0.1)
            send(ctl, 'set motion 1')
        time.sleep(0.6)
    assert until(lambda: len(s['bt'].asked()) >= 2, 8), s['bt'].asked()
    assert sorted(s['bt'].asked()) == ['connect AA:BB:CC:DD:EE:02', 'disconnect AA:BB:CC:DD:EE:01'], s['bt'].asked()


def test_the_screen_s_two_words_and_a_line_too_long_dropped(gate):
    root, s, ctl = gate
    send(ctl, 'x' * 100 + 'screenoff', 'screenoff', 'wake')
    assert until(lambda: s['sys'].asked() == ['screen off', 'screen on']), s['sys'].asked()


if __name__ == '__main__':
    import sys
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))


# ---- Key Tone (docs/gate.md#key-tone) ----

def keytone(root, tone, clicker):
    c = config(root).replace('[SYSSET]\n', f'[SYSSET]\nKEYTONE={tone}\n') + f'[IPOD]\nCLICKER={clicker}\n'
    (root/'mnt/data/config.ini').write_text(c)


@pytest.mark.parametrize('tone, clicker, jack, out, play, sys_', [
    (0, 0, 0, 'dac', [], []),                                  # Key Tone off
    (1, 0, 1, 'dac', ['click wheel', 'click button'], ['click', 'click']),  # Both: both, whatever listens
    (1, 1, 1, 'dac', [], []),                                  # Speaker with headphones in: quiet
    (1, 1, 0, 'bluetooth', [], []),                            # Speaker with Bluetooth listening: quiet
    (1, 1, 0, 'dac', [], ['click', 'click']),                  # Speaker with nothing listening: the buzzer
    (1, 2, 0, 'dac', ['click wheel', 'click button'], []),     # Headphones: the player's alone
])
def test_a_click_takes_the_clicker_s_route(gate, tone, clicker, jack, out, play, sys_):
    """clicker.c clicker_route: Off nothing; Both the mixed click and the buzzer; Speaker the buzzer while nothing
    listens; Headphones the mixed click; a press a button's"""
    root, s, ctl = gate
    keytone(root, tone, clicker)
    s['sys'].answers['jack'] = f'jack po={jack} bal=0'
    s['play'].answers['output'] = f'output {out}'
    s['play'].answers['click wheel'] = s['play'].answers['click button'] = 'ok'
    time.sleep(1.3)  # a tick: what listens
    send(ctl, 'click 0', 'click 1')
    time.sleep(1.0)
    assert [l for l in s['play'].asked() if l.startswith('click')] == play
    assert [l for l in s['sys'].asked() if l.startswith('click')] == sys_


@pytest.mark.parametrize('clicker, play, sys_', [
    (0, ['click beep'], ['click']),  # Both: the alert mixed in and the buzzer
    (1, [], ['click']),              # Speaker with nothing listening: the buzzer
    (2, ['click beep'], []),         # Headphones: the player's alone
])
def test_a_game_s_alert_takes_the_clicker_s_route_as_a_beep(gate, clicker, play, sys_):
    """engine.c eng_sfx(ENG_SFX_ALERT): the Clicker's third sound, clicker.c's {mcl-click\\beep}, by the same route as
    a click; the buzzer has one sound, so its click"""
    root, s, ctl = gate
    keytone(root, 1, clicker)
    s['sys'].answers['jack'] = 'jack po=0 bal=0'
    s['play'].answers['output'] = 'output dac'
    s['play'].answers['click beep'] = 'ok'
    time.sleep(1.3)  # a tick: what listens
    send(ctl, 'click 2')
    time.sleep(1.0)
    assert [l for l in s['play'].asked() if l.startswith('click')] == play
    assert [l for l in s['sys'].asked() if l.startswith('click')] == sys_


# ---- a keyboard's key tick (docs/gate.md#a-keys-tick) ----

@pytest.fixture(scope='session')
def pwm_shim(tmp_path_factory):
    """test/pwm_shim.c, the PWM driver's stand-in test/sysd.py preloads into q2sysd: each ioctl on a file named
    jz_pwm logged to $Q2PWM_LOG"""
    out = tmp_path_factory.mktemp('pwm')/'pwm_shim.so'
    subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror', '-o', str(out), str(ROOT/'test/pwm_shim.c'), '-ldl'], check=True)
    return out


class PwmGate:
    """q2gate with the shim preloaded and a stand-in dev/jz_pwm, started once it says it serves the pipe (its start's
    release written before that); slow makes each tick last that many times its MS (--tick-slow), so a test can act
    while one sounds"""
    def __init__(self, binary, root, shim, slow=None):
        self.root, self.log = root, root/'pwm.log'
        (root/'dev').mkdir(exist_ok=True)
        (root/'dev/jz_pwm').touch()
        args = [str(binary), '--root', str(root), '--sv', str(root/'sv')] + (['--tick-slow', str(slow)] if slow else [])
        self.p = subprocess.Popen(args, stderr=subprocess.PIPE, text=True,
                                  env=dict(os.environ, LD_PRELOAD=str(shim), Q2PWM_LOG=str(self.log)))
        self.said, serving = [], threading.Event()

        def read():
            for l in self.p.stderr:
                self.said.append(l)
                if "serving q2ui's pipe" in l:
                    serving.set()
        threading.Thread(target=read, daemon=True).start()
        assert serving.wait(5), ('q2gate did not start', self.said)
        self.ctl = os.open(root/'run/vamp/ui.ctl', os.O_WRONLY | os.O_NONBLOCK)

    def stamped(self):
        """the driver's calls, (ms, call)"""
        rows = self.log.read_text().splitlines() if self.log.exists() else []
        return [(int(t), c) for t, c in (r.split(' ', 1) for r in rows)]

    def calls(self):
        return [c for _, c in self.stamped()]

    def end(self, sig=signal.SIGTERM):
        if self.ctl is not None:
            os.close(self.ctl)
            self.ctl = None
        if self.p.poll() is None:
            self.p.send_signal(sig)
        return self.p.wait(5)


def pwm_state(calls):
    """the channels the driver has given out and each one's level, replayed from its calls"""
    held, level = set(), {}
    for c in calls:
        w = c.split()
        if w[0] == 'request':
            held.add(1)  # the shim answers channel 1
        elif w[0] == 'release':
            held.discard(int(w[1]))
        elif w[0] == 'level':
            level[int(w[1])] = int(w[2])
    return held, level


def tick_calls(hz):
    """one tick as the shape has it: the channel let go and taken, its pitch, 15% duty, then 0 and let go"""
    return ['release 1', 'request PC01', f'config {hz} 1', 'level 1 15', 'level 1 0', 'release 1']


WHEEL = iter(range(10, 10**6, 10))


def settle(g):
    """every line sent so far handled, each to the end of its pass: the pipe read empty, then a line in a pass after
    those answered (Wheel Sensitivity, written to config.ini in its own pass)"""
    def unread():
        return struct.unpack('i', fcntl.ioctl(g.ctl, termios.FIONREAD, b'\0' * 4))[0]
    assert until(lambda: unread() == 0, 6), 'the pipe never read'
    v = next(WHEEL) % 190 + 10
    v -= v % 10
    send(g.ctl, f'set wheel {v}')
    assert until(lambda: f'\nWHEELSENSITIVITY={v}\n' in config(g.root)), config(g.root)


@pytest.fixture
def pwm(binary, pwm_shim, tmp_path):
    """q2gate on the shim with Key Tone on, Speaker, nothing listening: the buzzer's route"""
    s = stand_ins(tmp_path)
    keytone(tmp_path, 1, 1)
    s['sys'].answers['jack'] = 'jack po=0 bal=0'
    s['play'].answers['click button'] = 'ok'
    g = PwmGate(binary, tmp_path, pwm_shim)
    settle(g)  # a status pass taken: what listens known
    yield g, s
    g.end()


def test_the_gate_lets_the_buzzer_go_at_its_start_and_names_tick_in_its_words(pwm):
    """the PWM's level 0 and its release before the pipe is served, so a start after a death mid-tick silences it;
    /tmp/q2gate.words written whole by then, naming tick"""
    g, s = pwm
    assert g.calls()[:2] == ['level 1 0', 'release 1'], g.calls()
    assert 'tick' in text(g.root, 'q2gate.words').split(), text(g.root, 'q2gate.words')
    assert not list((g.root/'tmp').glob('q2gate.words?*')), 'written beside itself and renamed'


TYPED = [(1900 + 25 * i, 4) for i in range(9)] + [(1340, 7), (2260, 6), (2700, 6)]  # q2ui's: a character's nine, erase, space, return


def test_each_key_s_tick_is_one_tick_of_its_pitch_and_length_on_the_buzzer(pwm):
    """what q2ui sends (ui/kb.c ui_keytick): RELEASE, REQUEST PC01, CONFIG at the pitch, LEVEL 15, MS later LEVEL 0
    and RELEASE; nothing to the player or the MCU on Speaker; and the range's edges taken"""
    g, s = pwm
    for hz, ms in TYPED + [(800, 1), (4000, 20), (800, 20), (4000, 1)]:
        before = len(g.calls())
        send(g.ctl, f'tick {hz} {ms}')
        assert until(lambda: len(g.calls()) >= before + 6), (hz, ms, g.calls()[before:])
        rows = g.stamped()[before:]
        assert [c for _, c in rows] == tick_calls(hz), (hz, ms, rows)
        took = rows[4][0] - rows[3][0]
        assert ms <= took < ms + 100, (hz, ms, took)
    settle(g)
    assert not [l for l in s['sys'].asked() if l.startswith('click')] and not [l for l in s['play'].asked() if l.startswith('click')]


@pytest.mark.parametrize('bad', ['tick 799 4', 'tick 4001 4', 'tick 2000 0', 'tick 2000 21', 'tick 2k 4', 'tick 2000 4 x',
                                 'tick 2000', 'tick +2000 4', 'tick -2000 4', 'tick 2000  4', 'tick 0x7d0 4', 'tick 2000 4.5',
                                 'tick 2000 -4', 'tick 99999999999 4', 'tick 2000 4 '])
def test_a_tick_out_of_range_or_not_two_decimals_is_dropped_not_clamped(pwm, bad):
    g, s = pwm
    before = len(g.calls())
    send(g.ctl, bad)
    settle(g)
    assert g.calls()[before:] == [], (bad, g.calls()[before:])
    send(g.ctl, 'tick 2000 4')
    assert until(lambda: g.calls()[before:] == tick_calls(2000)), 'the line after it taken'


def test_the_last_tick_of_a_pass_wins(pwm):
    g, s = pwm
    before = len(g.calls())
    send(g.ctl, 'tick 1900 4', 'tick 2100 4', 'tick 2700 6')  # one write: one read, one pass
    settle(g)
    assert g.calls()[before:] == tick_calls(2700), g.calls()[before:]


def test_a_tick_on_a_click_of_the_buzzer_is_dropped(pwm):
    """Speaker: a press's click on the buzzer (Q2SYS/1 click, the MCU's) and a tick in the same pass: the click alone"""
    g, s = pwm
    before = len(g.calls())
    send(g.ctl, 'click 1', 'tick 2000 4')
    settle(g)
    assert [l for l in s['sys'].asked() if l.startswith('click')] == ['click']
    assert g.calls()[before:] == [], g.calls()[before:]


@pytest.mark.parametrize('tone, clicker, jack, out, buzz, play', [
    (0, 0, 0, 'dac', False, []),                     # Key Tone off: nothing
    (1, 0, 1, 'dac', True, ['click button']),        # Both: both, whatever listens
    (1, 1, 0, 'dac', True, []),                      # Speaker with nothing listening: the buzzer
    (1, 1, 1, 'dac', False, []),                     # Speaker with headphones in: quiet
    (1, 1, 0, 'bluetooth', False, []),               # Speaker with Bluetooth listening: quiet
    (1, 1, 0, 'bluetooth soft', False, []),          # ... a speaker or a car: quiet
    (1, 2, 0, 'dac', False, ['click button']),       # Headphones: the player's button click in its place
])
def test_a_tick_takes_a_press_s_clicker_route(binary, pwm_shim, tmp_path, tone, clicker, jack, out, buzz, play):
    s = stand_ins(tmp_path)
    keytone(tmp_path, tone, clicker)
    s['sys'].answers['jack'] = f'jack po={jack} bal=0'
    s['play'].answers['output'] = f'output {out}'
    s['play'].answers['click button'] = 'ok'
    g = PwmGate(binary, tmp_path, pwm_shim)
    try:
        settle(g)
        before = len(g.calls())
        send(g.ctl, 'tick 2260 6')
        settle(g)
        assert g.calls()[before:] == (tick_calls(2260) if buzz else []), g.calls()[before:]
        assert [l for l in s['play'].asked() if l.startswith('click')] == play
        assert not [l for l in s['sys'].asked() if l.startswith('click')], 'never the MCU\'s click'
    finally:
        g.end()


@pytest.fixture
def slow(binary, pwm_shim, tmp_path):
    """the buzzer's route with each tick 100 times its length: 20 ms sounds 2 s"""
    s = stand_ins(tmp_path)
    keytone(tmp_path, 1, 1)
    s['sys'].answers['jack'] = 'jack po=0 bal=0'
    g = PwmGate(binary, tmp_path, pwm_shim, slow=100)
    settle(g)
    yield g, s
    g.end()


def sounding(g):
    return until(lambda: g.calls()[-1:] == ['level 1 15'], 3)


def test_a_tick_while_one_sounds_is_dropped(slow):
    g, s = slow
    before = len(g.calls())
    send(g.ctl, 'tick 2000 20')
    assert sounding(g), g.calls()[before:]
    send(g.ctl, 'tick 2700 6')
    settle(g)  # read and dropped while the first sounds (the pipe is read meanwhile)
    assert until(lambda: len(g.calls()[before:]) >= 6), g.calls()[before:]
    settle(g)
    assert g.calls()[before:] == tick_calls(2000), g.calls()[before:]


@pytest.mark.parametrize('how', [signal.SIGKILL, signal.SIGTERM])
def test_a_gate_stopped_mid_tick_never_leaves_the_buzzer_sounding(binary, pwm_shim, slow, how):
    """SIGTERM mid-tick: level 0 and the release before it exits, long before the tick's end. SIGKILL mid-tick leaves
    the channel held at 15%; the next start lets it go, level 0 and released, before it serves the pipe"""
    g, s = slow
    send(g.ctl, 'tick 2000 20')
    assert sounding(g), g.calls()
    assert pwm_state(g.calls()) == ({1}, {1: 15})
    at = time.monotonic()
    code = g.end(how)
    if how == signal.SIGTERM:
        assert code == 0 and time.monotonic() - at < 1.0, (code, time.monotonic() - at)
        assert pwm_state(g.calls()) == (set(), {1: 0}), g.calls()
        return
    assert code == -signal.SIGKILL and pwm_state(g.calls()) == ({1}, {1: 15}), 'killed sounding'
    again = PwmGate(binary, g.root, pwm_shim)
    try:
        assert pwm_state(again.calls()) == (set(), {1: 0}), again.calls()
    finally:
        again.end()


def jingle(root):
    """a stand-in Find My Vamp: the buzzer's mark held as q2sysd's jingle holds it (an exclusive flock on
    /run/vamp/buzzer.lock for the jingle's length); closed, the jingle is over"""
    f = open(root/'run/vamp/buzzer.lock', 'a+')
    fcntl.flock(f, fcntl.LOCK_EX | fcntl.LOCK_NB)
    return f


def test_a_tick_during_find_my_vamp_plays_nothing_and_after_it_plays(pwm):
    """the jingle is how a lost Q2 is found: no tick touches the channel while it holds the mark, its level and
    config left as the jingle set them; once it lets go the next tick plays"""
    g, s = pwm
    held = jingle(g.root)
    before = len(g.calls())
    send(g.ctl, 'tick 2000 4')
    settle(g)
    send(g.ctl, 'tick 2700 6')
    settle(g)
    assert g.calls()[before:] == [], g.calls()[before:]
    held.close()
    send(g.ctl, 'tick 2260 6')
    assert until(lambda: g.calls()[before:] == tick_calls(2260)), g.calls()[before:]


def test_a_restart_during_find_my_vamp_leaves_the_jingle_sounding(pwm, binary, pwm_shim):
    """q2gate's start lets the channel go only when no jingle holds the mark: one started while the jingle plays
    leaves the channel alone (no level 0, no release) and still plays nothing over it"""
    g, s = pwm
    held = jingle(g.root)
    g.end()
    before = len(g.calls())
    again = PwmGate(binary, g.root, pwm_shim)
    try:
        assert again.calls()[before:] == [], again.calls()[before:]
        send(again.ctl, 'tick 2000 4')
        settle(again)
        assert again.calls()[before:] == [], again.calls()[before:]
    finally:
        again.end()
        held.close()


def test_the_tick_is_announced_in_the_words_file_alone_never_the_status_file(gate):
    """on VampOS q2ui composes the status row itself and test/ui.py checks it byte for byte against this file: ticks
    and the keyboard's settings leave it exactly as it was, with no tick word; the words file says tick"""
    root, s, ctl = gate
    assert until(lambda: text(root, 'q2ui.status') == STATUS), text(root, 'q2ui.status')
    send(ctl, 'tick 2000 4', 'tick 2700 6', 'set keyboard 1', 'set keysound 0')
    assert until(lambda: '\nKEYSOUND=0\n' in config(root)), config(root)
    for v in (1, 0):  # two passes after: the first one's status written by the time the second's line is answered
        send(ctl, f'set dlna {v}')
        assert until(lambda: f'\nDLNA={v}\n' in config(root)), config(root)
    assert text(root, 'q2ui.status') == STATUS and 'tick' not in text(root, 'q2ui.status'), text(root, 'q2ui.status')
    assert text(root, 'q2gate.words').split() == ['tick']


def test_the_keyboard_and_key_sounds_are_kept_in_config_ini_every_other_byte_as_it_was(gate):
    """Settings > General > Keyboard (ui/page_keyboard.c): [Q2POD] KEYBOARD 0 QWERTY, 1 Groups, 2 Ring, 3 Strip, and
    KEYSOUND 0 or 1, through the one config.ini lock; anything else refused with the file's bytes untouched"""
    root, s, ctl = gate
    path = root/'mnt/data/config.ini'
    first = path.read_bytes()
    assert first.count(b'[Q2POD]\n') == 1

    def added(*lines):  # a key q2ini adds goes first in its section
        return first.replace(b'[Q2POD]\n', b'[Q2POD]\n' + ''.join(l + '\n' for l in lines).encode())
    send(ctl, 'set keyboard 2')
    assert until(lambda: path.read_bytes() == added('KEYBOARD=2')), path.read_bytes()
    send(ctl, 'set keysound 0')
    assert until(lambda: path.read_bytes() == added('KEYSOUND=0', 'KEYBOARD=2')), path.read_bytes()
    for v in (3, 0, 1):
        send(ctl, f'set keyboard {v}')
        assert until(lambda: path.read_bytes() == added('KEYSOUND=0', f'KEYBOARD={v}')), (v, path.read_bytes())
    send(ctl, 'set keysound 1')
    assert until(lambda: path.read_bytes() == added('KEYSOUND=1', 'KEYBOARD=1')), path.read_bytes()
    kept = path.read_bytes()
    for i, bad in enumerate(('set keyboard 4', 'set keyboard -1', 'set keysound 2', 'set keysound -1')):
        send(ctl, bad, f'set dlna {i % 2}')  # the switch after it: the line before it handled
        assert until(lambda: f'\nDLNA={i % 2}\n' in config(root)), (bad, config(root))
        assert path.read_bytes().replace(f'DLNA={i % 2}\n'.encode(), b'') == kept, (bad, path.read_bytes())


def test_folder_root_takes_a_top_level_card_folder_or_the_card(gate):
    """Playback > Library > Folders' Folder Root ([Q2POD] FOLDERROOT, patch/nav/rows_settings.c root_next and root_dir):
    a folder at the card's top that exists, not a dot-name, no '/', no space at either end, at most ROOT_MAX 200 bytes;
    an empty name the card itself; anything else refused"""
    root, s, ctl = gate
    for d in ('Music', 'My Albums', '.hidden', ' Edge', 'Edge ', 'Music/Sub'):
        (root/'mnt/mmc'/d).mkdir(parents=True, exist_ok=True)
    (root/'mnt/mmc/song.flac').write_text('x')

    def folder():
        import re
        m = re.search(r'\[Q2POD\][^\[]*?\nFOLDERROOT=([^\n]*)\n', config(root))
        return m and m[1]
    send(ctl, 'set folderroot My Albums')
    assert until(lambda: folder() == 'My Albums'), config(root)
    for i, bad in enumerate(('.hidden', ' Edge', 'Edge ', 'Music/Sub', 'song.flac', 'Nowhere', '..')):
        send(ctl, f'set folderroot {bad}', f'set dlna {i % 2}')  # the switch after it: the line before it handled
        assert until(lambda: f'\nDLNA={i % 2}\n' in config(root)) and folder() == 'My Albums', (bad, config(root))
    send(ctl, 'set folderroot Music')
    assert until(lambda: folder() == 'Music'), 'the refused ones wrote nothing in between'
    send(ctl, 'set folderroot ')
    assert until(lambda: folder() == ''), 'an empty name: the card'
    send(ctl, 'set folderroot Music', 'set folderroot')
    assert until(lambda: folder() == '') and config(root).count('FOLDERROOT=') == 1
