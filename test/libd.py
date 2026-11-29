#!/usr/bin/env python3
"""q2libd (libd/q2libd.c, docs/libd.md) built for this machine against its own FFmpeg and SQLite, run with --once on a
stand-in card: the songs' tags into /mnt/data/vamp/library.db's songtable (stock's columns), ids kept across scans,
unchanged files not read again, a changed one read again, a removed one gone, dot folders and other files left out;
a signed-in app's Q2CAT/1 catalogue into /mnt/mmc/.vamp/catalogue.db's servertable, a signed-out or cut-short one
left out; stock's database.db untouched; q2ui's own query (ui/lib.c's union) over the two; and Q2LIB/1, lyrics fetch
against a stand-in LRCLIB over HTTPS. Needs ffmpeg to make the songs and openssl for the stand-in's CA. Run it as
python3 test/libd.py (pytest). Q2LIBD_SOURCE builds another copy, to show a broken one fails."""
import os
import pathlib
import platform
import re
import signal
import sqlite3
import subprocess
import sys
import time

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import conformance  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'tools'))
import player  # noqa: E402
SOURCE = pathlib.Path(os.environ.get('Q2LIBD_SOURCE') or ROOT/'libd/q2libd.c')
# ui/lib.c's query with a server catalogue attached as cat, as q2ui runs it
Q2UI_SQL = ('select name, songer, id, album, track from (select name, songer, id, album, track from main.songtable union all '
            'select name, songer, id, album, track from cat.servertable) order by name collate nocase, id')

# ui/lib.c's length of a song, as q2ui computes it (a negative number: unknown)
Q2UI_SEC = 'select case when time_end > time then time_end - time else -1 - max(time, 0) end from songtable'
CUE = '''REM GENRE Rock
REM DATE 1999
PERFORMER "Cee"
TITLE "Live"
FILE "live.wav" WAVE
  TRACK 01 AUDIO
    TITLE "One"
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    TITLE "Two"
    PERFORMER "Dee"
    INDEX 00 00:03:00
    INDEX 01 00:04:00
  TRACK 03 AUDIO
    TITLE "Three"
    INDEX 01 00:07:37
'''


@pytest.fixture(scope='session')
def binary(tmp_path_factory):
    return compile_q2libd(tmp_path_factory.mktemp('libd'))


def compile_q2libd(out):
    """q2libd from SOURCE into the folder out (test/loglines.py builds it here too)"""
    src = out/'q2libd.c'
    src.write_bytes(SOURCE.read_bytes())
    inc = sorted(pathlib.Path(os.environ.get('Q2_THIRDPARTY_CACHE', pathlib.Path.home()/'.cache/q2-thirdparty')).glob('out/sqlite-*/usr/include'))
    lib = next(pathlib.Path('/usr/lib').glob('*-linux-gnu/libsqlite3.so.0'))
    tls = player.mbedtls('host')  # tools/player.py's: the image's mbedTLS release and settings, built for this machine
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O2', *(['-isystem', str(inc[-1])] if inc else []), '-I', str(conformance.PERM),
                    '-isystem', str(tls/'include'), '-o', str(out/'q2libd'), str(src), '-lavformat', '-lavcodec', '-lavutil', str(lib),
                    *(str(tls/'lib'/a) for a in ('libmbedtls.a', 'libmbedx509.a', 'libmbedcrypto.a')), '-pthread'], check=True)
    return out/'q2libd'


def song(path, seconds=1, **tags):
    path.parent.mkdir(parents=True, exist_ok=True)
    meta = [a for k, v in tags.items() for a in ('-metadata', f'{k}={v}')]
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', f'sine=frequency=440:duration={seconds}', *meta, str(path)],
                   check=True)


@pytest.fixture
def card(tmp_path):
    m = tmp_path/'mnt/mmc'
    song(m/'Music/Ann/First/01 Alpha.flac', title='Alpha', artist='Ann', album='First', track='1', date='2001', album_artist='Ann')
    song(m/'Music/Bob/b.mp3', title='Beta', artist='Bob', album='Second', track='7/12', lyrics='Line one\nLine two')
    (m/'Music/Ann/First/01 Alpha.lrc').write_text('[ar:Ann]\n[00:01.00]<00:01.00>Hello <00:01.50>world\n[00:02.00][00:04.00]Again\n')
    song(m/'loose.wav')
    song(m/'.hidden/c.flac', title='Hidden')
    (m/'Music/notes.txt').write_text('not music')
    (tmp_path/'mnt/data').mkdir(parents=True)
    stock = tmp_path/'mnt/data/database.db'
    sqlite3.connect(stock).execute('create table songtable(id integer primary key, name)').connection.commit()
    return tmp_path


def scan(binary, root):
    r = subprocess.run([str(binary), '--root', str(root), '--once'], capture_output=True, text=True, timeout=120)
    assert r.returncode == 0, r.stderr
    return r.stderr


def rows(root, sql='select fileurl, name, songer, album, track, year, albumsonger, id from songtable order by fileurl'):
    return sqlite3.connect(root/'mnt/data/vamp/library.db').execute(sql).fetchall()


def test_the_card_s_songs_with_their_tags(binary, card):
    stock = (card/'mnt/data/database.db').read_bytes()
    log = scan(binary, card)
    got = {r[0]: r[1:7] for r in rows(card)}
    assert got == {'/mnt/mmc/Music/Ann/First/01 Alpha.flac': ('Alpha', 'Ann', 'First', 1, 2001, 'Ann'),
                   '/mnt/mmc/Music/Bob/b.mp3': ('Beta', 'Bob', 'Second', 7, 0, ''),
                   '/mnt/mmc/loose.wav': ('loose', '', '', 0, 0, '')}
    assert 'card: 3 songs, 3 read' in log
    assert (card/'mnt/data/database.db').read_bytes() == stock, "stock's database is never touched"
    # stock's time and time_end are a CUE track's start and end (patch/offsets.inc REC_CUE_START): a whole file is 0 to
    # its length, which q2ui's lib.c reads as time_end - time
    spans = dict((r[0], r[1:]) for r in rows(card, 'select fileurl, time, time_end from songtable'))
    assert spans['/mnt/mmc/loose.wav'] == (0, 1)
    assert rows(card, Q2UI_SEC + " where fileurl = '/mnt/mmc/loose.wav'") == [(1,)]


def test_ids_stay_unchanged_files_are_not_read_and_changes_are(binary, card):
    scan(binary, card)
    ids = {r[0]: r[7] for r in rows(card)}
    log = scan(binary, card)
    assert 'card: 3 songs, 0 read' in log and {r[0]: r[7] for r in rows(card)} == ids
    m = card/'mnt/mmc'
    (m/'loose.wav').unlink()
    song(m/'Music/Bob/b.mp3', title='Beta Two', artist='Bob', album='Second')
    os.utime(m/'Music/Bob/b.mp3', (time.time() + 5, time.time() + 5))
    song(m/'new.flac', title='Gamma')
    log = scan(binary, card)
    got = {r[0]: (r[1], r[7]) for r in rows(card)}
    assert '/mnt/mmc/loose.wav' not in got and got['/mnt/mmc/Music/Bob/b.mp3'] == ('Beta Two', ids['/mnt/mmc/Music/Bob/b.mp3'])
    assert got['/mnt/mmc/Music/Ann/First/01 Alpha.flac'][1] == ids['/mnt/mmc/Music/Ann/First/01 Alpha.flac']
    assert got['/mnt/mmc/new.flac'][1] > max(ids.values()) and 'card: 3 songs, 2 read' in log


def test_each_tag_by_its_own_key_whatever_comes_before_it(binary, card):
    # FFmpeg names a tag by its key's start too: asked for "album" with no exact-key match, a file whose album_artist (or
    # ALBUMSORT) comes first answers with that. Each key below has a longer one sharing its start written before it.
    m = card/'mnt/mmc'
    for name in ('x.flac', 'x.mp3'):
        song(m/'Trap'/name, album_artist='The AA', album='The Album', artistsort='Sort, Art', artist='Art',
             titlesort='Sort Title', title='Title', composersort='Sort, Comp', composer='Comp', tracktotal='12', track='3',
             disctotal='2', disc='1', date_released='1980', date='2004')
    scan(binary, card)
    got = rows(card, "select fileurl, album, albumsonger, songer, name, composer, track, cd_num, year from songtable"
                     " where fileurl like '/mnt/mmc/Trap/%' order by fileurl")
    want = ('The Album', 'The AA', 'Art', 'Title', 'Comp', 3, 1, 2004)
    assert got == [('/mnt/mmc/Trap/x.flac', *want), ('/mnt/mmc/Trap/x.mp3', *want)]


def test_a_library_read_by_an_older_reader_is_read_again_its_ids_kept(binary, card):
    scan(binary, card)
    lib = card/'mnt/data/vamp/library.db'
    ids = {r[0]: r[7] for r in rows(card)}
    c = sqlite3.connect(lib)
    c.execute("update songtable set album = 'Wrong' where fileurl like '%Alpha.flac'")
    c.commit(), c.close()
    log = scan(binary, card)  # same reader: an unchanged file keeps its row, even one that differs from its tags
    assert 'card: 3 songs, 0 read' in log and rows(card)[0][3] == 'Wrong'
    c = sqlite3.connect(lib)
    c.execute('pragma user_version = 0')  # as the scanner before reader 1 left it
    c.commit(), c.close()
    log = scan(binary, card)
    assert 'card: 3 songs, 3 read' in log and rows(card)[0][3] == 'First' and {r[0]: r[7] for r in rows(card)} == ids
    assert sqlite3.connect(lib).execute('pragma user_version').fetchone()[0] >= 1


def catalogue(root, app, lines, rows=None, signed_in=True):
    d = root/'mnt/mmc'/f'.{app}'
    d.mkdir(parents=True, exist_ok=True)
    body = ''.join(l + '\n' for l in lines)
    n = rows if rows is not None else sum(1 for l in lines if l[:2] in ('s\t', 'p\t', 'i\t'))
    (d/'catalogue.tsv').write_text(f'#Q2CAT/1\tseq=1\taccount=0123abcd\trows={n}\n' + body)
    if signed_in:
        (d/'credentials').write_text('x')


S1 = 's\tsid1\tServer%09Song\tSam\tSam\tLive\talb1\t1999\t1\t3\t200\tRock\tflac\t\t1000\t'
S2 = 's\tsid2\tOther\tSue\t\tB-Sides\talb2\t0\t0\t1\t100\tPop\tmp3'


def test_a_signed_in_app_s_catalogue_and_only_it(binary, card):
    catalogue(card, 'subsonic', [S1, S2, 'p\tpl1\tMix', 'i\tpl1\tsid1\t'])
    catalogue(card, 'other', [S1], signed_in=False)
    catalogue(card, 'zshort', [S1, S2], rows=5)  # after subsonic: slots go by name, so subsonic is slot 0
    scan(binary, card)
    db = sqlite3.connect(card/'mnt/mmc/.vamp/catalogue.db')
    got = db.execute('select id, name, songer, album, track, year, fileurl, style from servertable order by id').fetchall()
    assert got == [(0x40000000, 'Server\tSong', 'Sam', 'Live', 3, 1999, '/mnt/mmc/.subsonic/cat/alb1/sid1.flac', 'Rock'),
                   (0x40000001, 'Other', 'Sue', 'B-Sides', 1, 0, '/mnt/mmc/.subsonic/cat/alb2/sid2.mp3', 'Pop')]


def test_q2ui_s_query_reads_both(binary, card):
    catalogue(card, 'subsonic', [S2])
    scan(binary, card)
    db = sqlite3.connect(card/'mnt/data/vamp/library.db')
    db.execute('attach ? as cat', (str(card/'mnt/mmc/.vamp/catalogue.db'),))
    assert [r[0] for r in db.execute(Q2UI_SQL)] == ['Alpha', 'Beta', 'loose', 'Other']


def test_as_a_service_an_empty_library_first_then_the_card_once_mounted(binary, card):
    after = card/'after'
    p = subprocess.Popen([str(binary), '--root', str(card), '--after', f'echo x >> {after}'], stderr=subprocess.PIPE)
    try:
        end = time.monotonic() + 5
        while not after.exists() and time.monotonic() < end:
            time.sleep(0.1)
        assert rows(card) == [] and after.read_text() == 'x\n', 'no card yet: an empty library, and --after run'
        (card/'proc').mkdir()
        (card/'proc/mounts').write_text('/dev/mmcblk4p1 /mnt/mmc vfat rw 0 0\n')
        end = time.monotonic() + 15
        while len(rows(card)) < 3 and time.monotonic() < end:
            time.sleep(0.2)
        assert len(rows(card)) == 3
        time.sleep(0.5)
        assert after.read_text().count('x') >= 2, 'and --after again once the card is read'
    finally:
        p.terminate()
        p.wait(10)




# ---- covers, playlists, duplicates (docs/libd.md) ----

def picture(path, colour):
    path.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-f', 'lavfi', '-i', f'color=c={colour}:s=32x32', '-frames:v', '1', str(path)], check=True)


def test_covers_from_the_file_s_own_picture_else_its_folder_s(binary, card):
    m = card/'mnt/mmc'
    pic = card/'art.jpg'
    picture(pic, 'red')
    plain = m/'Music/Cleo/c.mp3'
    song(plain, title='Gamma', artist='Cleo', album='Third')
    subprocess.run(['ffmpeg', '-v', 'error', '-y', '-i', str(plain), '-i', str(pic), '-map', '0', '-map', '1', '-c', 'copy',
                    '-disposition:v', 'attached_pic', '-metadata', 'title=Gamma', '-metadata', 'artist=Cleo', '-metadata', 'album=Third',
                    str(m/'Music/Cleo/own.mp3')], check=True)
    plain.unlink()
    picture(m/'Music/Ann/First/cover.jpg', 'blue')
    scan(binary, card)
    got = dict(rows(card, 'select s.fileurl, c.file from songtable s left join vamp_cover c on c.id = s.id'))
    own, folder = got['/mnt/mmc/Music/Cleo/own.mp3'], got['/mnt/mmc/Music/Ann/First/01 Alpha.flac']
    assert own and (card/own.lstrip('/')).read_bytes() == pic.read_bytes(), "the file's own picture, byte for byte"
    assert folder and (card/folder.lstrip('/')).read_bytes() == (m/'Music/Ann/First/cover.jpg').read_bytes(), "its folder's cover.jpg"
    assert got['/mnt/mmc/Music/Bob/b.mp3'] is None and got['/mnt/mmc/loose.wav'] is None, 'none without a picture'
    scan(binary, card)  # unchanged files are not read again: their covers kept
    assert dict(rows(card, 'select s.fileurl, c.file from songtable s left join vamp_cover c on c.id = s.id')) == got


def test_playlists_from_the_card_s_m3u_files(binary, card):
    d = card/'mnt/mmc/_explaylist_data'
    d.mkdir(parents=True)
    (d/'Mix.m3u').write_bytes('﻿#EXTM3U\n#EXTINF:1,Beta\n/mnt/mmc/Music/Bob/b.mp3\r\n../loose.wav\n'
                              '..\\Music\\Ann\\First\\01 Alpha.flac\n/mnt/mmc/gone.flac\n\n'.encode())
    (d/'A list.m3u8').write_text('/mnt/mmc/loose.wav\n')
    (d/'notes.txt').write_text('/mnt/mmc/loose.wav\n')
    log = scan(binary, card)
    got = rows(card, 'select id, name, fileurl, cd_num from playlist order by id')
    assert got == [(1, 'A list', '', 1), (2, 'Mix', '', 2),
                   (101, 'loose', '/mnt/mmc/loose.wav', 1),
                   (102, 'Beta', '/mnt/mmc/Music/Bob/b.mp3', 2), (103, 'loose', '/mnt/mmc/loose.wav', 2),
                   (104, 'Alpha', '/mnt/mmc/Music/Ann/First/01 Alpha.flac', 2)]
    assert 'playlist Mix: 3 songs, some not in the library left out' in log


def test_a_server_song_that_is_a_card_song_is_listed_once(binary, card):
    same = 's\tsidA\tAlpha\tAnn\tAnn\tFirst\talbA\t2001\t1\t1\t1\tRock\tflac'
    other_take = 's\tsidB\tBeta\tBob\t\tSecond\talbB\t0\t0\t7\t60\tPop\tmp3'  # Bob's Beta, 59 s longer: not the card's
    catalogue(card, 'subsonic', [same, other_take, S2])
    log = scan(binary, card)
    db = sqlite3.connect(card/'mnt/mmc/.vamp/catalogue.db')
    assert [r[0] for r in db.execute('select name from servertable order by id')] == ['Beta', 'Other']
    assert db.execute('select id, fileurl from serverdup').fetchall() == [(0x40000000, '/mnt/mmc/Music/Ann/First/01 Alpha.flac')]
    assert '1 server songs are card songs: left out' in log


def test_as_a_service_a_new_playlist_is_read_within_its_look(binary, card):
    (card/'proc').mkdir()
    (card/'proc/mounts').write_text('/dev/mmcblk4p1 /mnt/mmc vfat rw 0 0\n')
    p = subprocess.Popen([str(binary), '--root', str(card)], stderr=subprocess.DEVNULL)
    try:
        time.sleep(3)
        d = card/'mnt/mmc/_explaylist_data'
        d.mkdir()
        (d/'Late.m3u').write_text('/mnt/mmc/loose.wav\n')
        end, got = time.monotonic() + 15, []
        while time.monotonic() < end and not got:
            time.sleep(0.5)
            got = rows(card, 'select name from playlist where id <= 100')
        assert got == [('Late',)]
    finally:
        p.terminate()
        p.wait(5)


# ---- offline copies (docs/libd.md#offline-copies) ----

COPY = '/mnt/mmc/.subsonic/stream/acct/hi/a/Server Song [sid1].flac'


def meta(root):
    return sqlite3.connect(root/'mnt/mmc/.vamp/catalogue.db').execute(
        'select id, app, sid, local from servermeta order by id').fetchall()


def test_offline_copies_from_the_catalogue_and_catalogue_avail_in_order(binary, card):
    s3 = 's\tsid3\tThird\tSue\t\tB-Sides\talb2\t0\t0\t2\t100\tPop\tmp3\t/mnt/mmc/.subsonic/stream/x/Third [sid3].mp3\t9\t'
    s4 = 's\tsid4\tFourth\tSue\t\tB-Sides\talb2\t0\t0\t3\t100\tPop\tmp3\t/mnt/mmc/../etc/passwd\t9\t'
    catalogue(card, 'subsonic', [S1, S2, s3, s4])
    (card/'mnt/mmc/.subsonic/catalogue.avail').write_text(
        f'sid9\t/mnt/mmc/x.flac\nsid2\t/mnt/mmc/.subsonic/old.mp3\n{"sid1"}\t{COPY}\n-sid2\nsid4\t/tmp/off-card.mp3\n'
        'sid2\t/mnt/mmc/cut-short.mp3')
    scan(binary, card)
    assert meta(card) == [(0x40000000, 'subsonic', 'sid1', COPY), (0x40000001, 'subsonic', 'sid2', None),
                          (0x40000002, 'subsonic', 'sid3', '/mnt/mmc/.subsonic/stream/x/Third [sid3].mp3'),
                          (0x40000003, 'subsonic', 'sid4', None)], \
        "the tsv's copy, avail's lines in order, an off-card path none, and a cut last line not yet read"


def test_a_server_song_that_is_a_card_song_has_no_offline_copy_row(binary, card):
    same = 's\tsidA\tAlpha\tAnn\tAnn\tFirst\talbA\t2001\t1\t1\t1\tRock\tflac\t/mnt/mmc/.subsonic/stream/a [sidA].flac'
    catalogue(card, 'subsonic', [same, S2])
    scan(binary, card)
    assert [r[2] for r in meta(card)] == ['sid2']


def test_as_a_service_new_avail_lines_are_applied_in_place_within_seconds(binary, card):
    (card/'proc').mkdir()
    (card/'proc/mounts').write_text('/dev/mmcblk4p1 /mnt/mmc vfat rw 0 0\n')
    catalogue(card, 'subsonic', [S1, S2])
    avail = card/'mnt/mmc/.subsonic/catalogue.avail'
    avail.write_text('')
    after = card/'after'
    p = subprocess.Popen([str(binary), '--root', str(card), '--after', f'echo x >> {after}'], stderr=subprocess.DEVNULL)
    try:
        end = time.monotonic() + 15
        while time.monotonic() < end and not (card/'mnt/mmc/.vamp/catalogue.db').exists():
            time.sleep(0.2)
        time.sleep(1)
        ran = after.read_text()
        ino = (card/'mnt/mmc/.vamp/catalogue.db').stat().st_ino
        with avail.open('a') as f:
            f.write(f'sid1\t{COPY}\n')
        end = time.monotonic() + 4
        while time.monotonic() < end and meta(card)[0][3] is None:
            time.sleep(0.2)
        assert meta(card)[0][3] == COPY, 'a new line within a few seconds, not at the next 10 s look'
        with avail.open('a') as f:
            f.write('-sid1\nsid2\t/mnt/mmc/two.mp3\n')
        time.sleep(2.5)
        assert [r[3] for r in meta(card)] == [None, '/mnt/mmc/two.mp3']
        avail.write_text(f'sid1\t{COPY}\n')  # shorter: read whole again
        time.sleep(2.5)
        assert [r[3] for r in meta(card)] == [COPY, '/mnt/mmc/two.mp3']
        assert (card/'mnt/mmc/.vamp/catalogue.db').stat().st_ino == ino, 'in place: the catalogue not written again'
        assert after.read_text() == ran, 'nor q2ui told'
    finally:
        p.terminate()
        p.wait(10)


# ---- the servers' playlists (docs/libd.md#the-servers-playlists) ----

def test_the_servers_playlists_and_their_items_in_order(binary, card):
    catalogue(card, 'subsonic', [S1, 'p\tpl1\tMix', 'i\tpl1\tsid2\t', 'i\tpl1\tsid1\t', 'i\tpl1\tsidX\t/mnt/mmc/Music/Bob/b.mp3',
                                 S2, 'p\tpl2\tLate%09Night', 'i\tpl2\tsid1\t/mnt/mmc/../etc/passwd'])
    catalogue(card, 'zshort', ['p\tpl9\tGone', 'i\tpl9\tsid1\t'], rows=5)
    scan(binary, card)
    db = sqlite3.connect(card/'mnt/mmc/.vamp/catalogue.db')
    assert db.execute('select app, pid, name from serverpl order by rowid').fetchall() == [
        ('subsonic', 'pl1', 'Mix'), ('subsonic', 'pl2', 'Late\tNight')], 'a cut-short catalogue keeps none'
    assert db.execute('select app, pid, pos, sid, path from serveritem order by app, pid, pos').fetchall() == [
        ('subsonic', 'pl1', 0, 'sid2', None), ('subsonic', 'pl1', 1, 'sid1', None),
        ('subsonic', 'pl1', 2, 'sidX', '/mnt/mmc/Music/Bob/b.mp3'), ('subsonic', 'pl2', 0, 'sid1', None)], \
        "each item in the file's order, a synced song's card path, an off-card path none"


# ---- Vamp API 1 (docs/platform/library.md) ----

def test_conformance_library(binary, card):
    d = card/'mnt/mmc/_explaylist_data'
    d.mkdir(parents=True)
    (d/'Mix.m3u').write_text('/mnt/mmc/loose.wav\n')
    catalogue(card, 'subsonic', [S1, S2])
    scan(binary, card)
    files = {'library.db': card/'mnt/data/vamp/library.db', 'catalogue.db': card/'mnt/mmc/.vamp/catalogue.db'}
    for name, tables in conformance.schemas().items():
        db = sqlite3.connect(files[name])
        got = {t: [c[1] for c in db.execute(f'pragma table_info({t})')]
               for (t,) in db.execute("select name from sqlite_master where type = 'table' and name not like 'sqlite_%'")}
        assert got == tables, f'{name} is not what docs/platform/library.md says'
    ids = [r[0] for r in rows(card, 'select id from songtable')]
    assert ids and max(ids) < 0x40000000
    server = [r[0] for r in sqlite3.connect(files['catalogue.db']).execute('select id from servertable')]
    assert server and all(0x40000000 <= i < 0x40000000 + 4 * 0x01000000 for i in server)


# ---- Q2LIB/1 (docs/platform/library.md#q2lib1-the-library-socket) ----

STOCK_PLAYLIST = ('create table if not exists playlist(id integer primary key, filename varchar(512), fileurl varchar(1024),'
                  ' album varchar(512), songer varchar(256), style varchar(128), name varchar(512), composer varchar(256),'
                  ' albumsonger varchar(256), year integer, track integer, cd_num integer, time integer, time_end integer,'
                  ' time_create integer, Initial integer, bitdepth integer, samprate integer)')


@pytest.mark.parametrize('stock', ['none', 'no playlist table'])
def test_q2lib_answers_without_stock_s_playlists(binary, card, stock):
    """a card with no stock database.db, or one without its playlist table (VampOS's own image at first boot): Q2LIB/1
    still answers, the Q2's playlists none (the stand-in tables are in memory, beside the read-only library)"""
    if stock != 'none':
        (card/'mnt/data').mkdir(parents=True, exist_ok=True)
        sqlite3.connect(card/'mnt/data/database.db').execute('create table other(x)').connection.commit()
    s = Served(binary, card, no_stock=True)
    try:
        assert lines(s.sock, 'Q2LIB/1', 'song 1', want=2)[1].startswith('song id=1 title=Alpha ')
    finally:
        s.stop()


def stock_playlist(root, n, name, urls):
    """playlist n of today's firmware in stock's database.db, as patch/playlists.c ringnav_playlist_create makes its
    header (id and cd_num n) and stock's batch add its songs (ids above 100, cd_num n; only fileurl matters here)"""
    db = sqlite3.connect(root/'mnt/data/database.db')
    db.execute(STOCK_PLAYLIST)
    db.execute("insert into playlist values (?, ?, '', '', '', '', ?, '', '', 0, 0, ?, 0, 0, 0, 0, 0, 0)", (n, name, name, n))
    for u in urls:
        top = db.execute('select max(max(id), 100) from playlist').fetchone()[0]
        db.execute('insert into playlist(id, fileurl, cd_num) values (?, ?, ?)', (top + 1, u, n))
    db.commit()


class Served:
    """q2libd running (not --once) on the conformance page's stand-in card, its socket up and its first scan written;
    with certs, the app signed in to a stand-in Subsonic server (self.server) over HTTPS with the run's CA as the
    image's CA file"""
    def __init__(self, binary, root, perms=conformance.PERMISSIONS, args=(), certs=None, no_stock=False, env=None, popen=None):
        m = root/'mnt/mmc'
        picture(m/'Music/Ann/First/cover.jpg', 'blue')
        d = m/'_explaylist_data'
        d.mkdir(parents=True)
        (d/'Road.m3u').write_text('/mnt/mmc/Music/Bob/b.mp3\n../Music/Ann/First/01 Alpha.flac\n')
        catalogue(root, 'subsonic', [S1, S2, 'p\tpl1\tMix', 'i\tpl1\tsid1\t'])
        if not no_stock:
            stock_playlist(root, 0, 'Gym', ['/mnt/mmc/Music/Ann/First/01 Alpha.flac'])
        self.server = None
        if certs:
            (root/'etc').mkdir(parents=True, exist_ok=True)
            (root/'etc/scrobble-ca.pem').write_bytes((certs/'ca.pem').read_bytes())
            (root/'etc/ssl/certs').mkdir(parents=True, exist_ok=True)
            (root/'etc/ssl/certs/ca-certificates.crt').write_bytes((certs/'ca.pem').read_bytes())
            self.server = Subsonic(certs)
            self.server.lyrics['sid1'] = [{'synced': False, 'line': [{'value': 'Not this'}]},
                                          {'synced': True, 'offset': 0, 'line': [{'start': 1000, 'value': 'Hello server'},
                                                                                 {'start': 2500, 'value': 'Line two'}]}]
            sign_in(root, self.server.url)
        (root/'proc').mkdir()
        (root/'proc/mounts').write_text('/dev/mmcblk0p1 /mnt/mmc vfat rw 0 0\n')
        conformance.accounts(root, perms)
        self.sock = root/'run/vamp/lib.sock'
        self.p = subprocess.Popen([str(binary), '--root', str(root), *args], stderr=subprocess.PIPE, text=True,
                                  env=None if env is None else {**os.environ, **env}, **(popen or {}))
        end = time.monotonic() + 30
        while time.monotonic() < end and not (self.sock.exists() and (root/'mnt/mmc/.vamp/catalogue.db').exists()):
            time.sleep(0.1)
        assert self.sock.exists(), 'no /run/vamp/lib.sock'

    def stop(self):
        self.p.terminate()
        self.p.wait(10)


@pytest.fixture
def served(binary, card, certs):
    s = Served(binary, card, certs=certs)
    yield s
    s.stop()


def lines(sock, *sent, want=1, timeout=8):
    import socket
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    c.connect(str(sock))
    c.settimeout(timeout)
    f = c.makefile('rw')
    got = []
    for line in sent:
        f.write(line + '\n')
        f.flush()
    try:
        while len(got) < want:
            got.append(f.readline().rstrip('\n'))
    finally:
        c.close()
    return got


def answer(sock, command, timeout=8):
    """a listing's lines after the hello, up to and with its last (ok, or an err)"""
    import socket
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    c.connect(str(sock))
    c.settimeout(timeout)
    f = c.makefile('rw')
    f.write(f'Q2LIB/1\n{command}\n')
    f.flush()
    got = []
    try:
        assert f.readline().rstrip('\n') == 'Q2LIB/1 ok'
        while not got or not (got[-1] == 'ok' or got[-1].startswith('err ')):
            line = f.readline()
            assert line, f'the connection closed after {got}'
            got.append(line.rstrip('\n'))
    finally:
        c.close()
    return got


def test_conformance_q2lib_every_command_is_on_the_page():
    conformance.check_coverage('library.md')


@pytest.mark.parametrize('n', range(len(conformance.blocks('library.md'))))
def test_conformance_q2lib(served, n):
    conformance.replay(served.sock, conformance.blocks('library.md')[n])


def test_q2lib_lyrics_from_a_gb18030_sidecar_and_upper_case_one(served, card):
    m = card/'mnt/mmc'
    (m/'loose.LRC').write_bytes('[00:01.50]\u4f60\u597d\n[00:00.50]\u4e16\u754c'.encode('gb18030'))
    got = lines(served.sock, 'Q2LIB/1', 'lyrics 3', want=5)
    assert got[1:] == ['lyrics id=3 kind=line source=file lines=2', 'line at=500 text=\u4e16\u754c words=',
                       'line at=1500 text=\u4f60\u597d words=', 'ok'], 'GB18030 as UTF-8 (sent as it is: the common shape encodes no high byte), in time order, from .LRC'


def test_q2lib_playlist_add_writes_today_s_playlists_in_stock_s_form(served, card):
    """Add to Playlist (patch/playlists.c pick_done): a song added to one of today's firmware's playlists, stock's
    database.db playlist, as stock's batch add files it (its library row copied, an id above every other, the
    playlist's cd_num), once; New Playlist making "New Playlist N" at the first free number, the header as
    ringnav_playlist_create writes it; a server song's row from the catalogue"""
    stock = card/'mnt/data/database.db'
    got = lines(served.sock, 'Q2LIB/1', 'playlist add q2=0 2', 'playlist add q2=0 2', 'playlist add new 3',
                'playlist add q2=0 1073741824', 'playlist add q2=0 99', 'playlist add q2=7 2', 'playlist add id=1 2',
                'playlist add q2=0', 'playlists', want=14)
    assert got[1:9] == ['added q2=0 name=Gym', 'err had', 'added q2=1 name=New%20Playlist%202', 'added q2=0 name=Gym',
                        'err none', 'err none', 'err argument', 'err argument'], got
    assert got[9:] == ['playlist id=1 name=Road songs=2', 'playlist q2=0 name=Gym songs=3',
                       'playlist q2=1 name=New%20Playlist%202 songs=1', 'playlist app=subsonic pid=pl1 name=Mix songs=1', 'ok'], got
    db = sqlite3.connect(stock)
    lib = sqlite3.connect(card/'mnt/data/vamp/library.db')
    beta = lib.execute("select filename, fileurl, album, songer, style, name, composer, albumsonger, year, track, time,"
                       " time_end, time_create, Initial, 0, 0 from songtable where id = 2").fetchone()
    assert lib.execute('select samprate from songtable where id = 2').fetchone()[0] > 0, 'a row with a rate to leave out'
    assert db.execute("select filename, fileurl, album, songer, style, name, composer, albumsonger, year, track, time,"
                      " time_end, time_create, Initial, bitdepth, samprate from playlist where id = 102").fetchone() == beta, \
        "Beta's row copied under the next id, bitdepth and samprate 0 as stock's toolsInsertDbTable writes them"
    assert db.execute('select id, cd_num from playlist where id > 100 order by id').fetchall() == [
        (101, 0), (102, 0), (103, 1), (104, 0)], 'ids above every other, each under its playlist'
    assert db.execute('select * from playlist where id = 1').fetchone() == (
        1, 'New Playlist 2', '', '', '', '', 'New Playlist 2', '', '', 0, 0, 1, 0, 0, 0, 0, 0, 0), "today's header"
    assert db.execute('select fileurl, name from playlist where id = 104').fetchone() == (
        '/mnt/mmc/.subsonic/cat/alb1/sid1.flac', 'Server\tSong'), "the server song's catalogue row"
    assert [g.split(' title=')[1].split(' ')[0] for g in lines(served.sock, 'Q2LIB/1', 'playlist q2=0', want=5)[1:4]] == [
        'Alpha', 'Beta', 'Server%09Song'], 'in the order added'


def test_q2lib_add_to_on_the_go_appends_to_today_s_store(served, card):
    """Add to On-The-Go (nav/hold_menu.c QA_OTG: patch/playlists.c playlist_add(r, ON_THE_GO), stock's batch add):
    a song appended to today's On-The-Go, stock's database.db playlist rows with cd_num 100 and no header, after the
    songs already there, which stay as they were, as does every other row of the file; once, as "Already in
    On-The-Go"; listed in the order added, and never as a playlist"""
    stock = card/'mnt/data/database.db'
    db = sqlite3.connect(stock)
    lib = sqlite3.connect(card/'mnt/data/vamp/library.db')
    cols = ('filename, fileurl, album, songer, style, name, composer, albumsonger, year, track, time, time_end,'
            ' time_create, Initial')
    alpha = lib.execute(f'select {cols} from songtable where id = 1').fetchone()
    # today's On-The-Go: Alpha, then the server song, each a whole row as stock's batch add filed it (102, 103)
    db.execute(f'insert into playlist(id, {cols}, cd_num, bitdepth, samprate) values (102, {", ".join("?" * 14)}, 100, 0, 0)',
               alpha)
    db.execute("insert into playlist(id, filename, fileurl, name, cd_num, time, time_end) values (103, 'sid1.flac',"
               " '/mnt/mmc/.subsonic/cat/alb1/sid1.flac', 'Server\tSong', 100, 0, 200)")
    db.execute('create table myfav(fileurl, name)')
    db.execute("insert into myfav values ('/mnt/mmc/loose.wav', 'loose')")
    db.commit()
    before = list(db.iterdump())
    db.close()
    got = lines(served.sock, 'Q2LIB/1', 'playlist add otg 2', 'playlist add otg 2', 'playlist add otg 99',
                'playlist add otg', 'playlist add otg 2 3', want=6)
    assert got[1:] == ['added otg', 'err had', 'err none', 'err argument', 'err argument'], got
    listed = answer(served.sock, 'playlist otg')
    assert [g.split(' title=')[1].split(' ')[0] for g in listed[:-1]] == ['Alpha', 'Server%09Song', 'Beta'] and \
        listed[-1] == 'ok', f'the songs there first, then the one added: {listed}'
    assert answer(served.sock, 'playlists') == ['playlist id=1 name=Road songs=2', 'playlist q2=0 name=Gym songs=1',
                                                'playlist app=subsonic pid=pl1 name=Mix songs=1', 'ok'], 'On-The-Go is no playlist row'
    db = sqlite3.connect(stock)
    after = list(db.iterdump())
    extra = [s for s in after if s not in before]
    assert [s for s in before if s not in after] == [] and len(extra) == 1 and len(after) == len(before) + 1, \
        f'every row there before kept as it was, one added: {extra}'
    beta = lib.execute(f'select {cols}, 0, 0 from songtable where id = 2').fetchone()
    assert db.execute(f'select {cols}, bitdepth, samprate from playlist where id = 104 and cd_num = 100').fetchone() == beta, \
        "Beta's library row copied whole under the next id and cd_num 100, bitdepth and samprate 0, as stock's batch add"
    assert db.execute('select count(*) from playlist where id <= 100').fetchone() == (1,), 'no header made for it'


def test_q2lib_playlist_add_needs_the_library_write_permission(binary, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'library-write'])
    try:
        assert lines(s.sock, 'Q2LIB/1', 'playlist add q2=0 2', 'playlist add new 2', 'playlist add otg 2',
                     want=4)[1:] == ['err permission'] * 3
        assert sqlite3.connect(card/'mnt/data/database.db').execute('select count(*) from playlist').fetchone() == (2,)
    finally:
        s.stop()


def test_q2lib_delete_takes_a_song_out_of_the_library_and_with_file_off_the_card(binary, card):
    """Delete Song (stock's playermore_delete_song): the song's rows out of library.db in place; with "Also delete
    source file" its file off the card too; a CUE track's file is its other tracks', so only its row goes"""
    m = card/'mnt/mmc/Music/Live'
    song(m/'live.flac', seconds=10)
    (m/'live.cue').write_bytes(CUE.encode())
    s = Served(binary, card)
    try:
        lib = card/'mnt/data/vamp/library.db'
        ids = dict(sqlite3.connect(lib).execute('select name, id from songtable'))
        two, loose, beta = ids['Two'], ids['loose'], ids['Beta']
        got = lines(s.sock, 'Q2LIB/1', f'delete {loose}', f'song {loose}', f'delete {beta} file', f'song {beta}', 'delete 99',
                    'delete 1073741824', 'delete 1 files', 'delete x', f'delete {two} file', f'delete {two}', want=11)
        assert got[1:] == ['ok', 'err none', 'ok', 'err none', 'err none', 'err none', 'err argument', 'err argument',
                           'err cue', 'ok'], got
        assert (card/'mnt/mmc/loose.wav').exists(), 'the library alone: the file stays'
        assert not (card/'mnt/mmc/Music/Bob/b.mp3').exists(), 'with file: off the card'
        assert (m/'live.flac').exists(), "a CUE track's file stays"
        db = sqlite3.connect(lib)
        for table in ('songtable', 'vamp_files', 'vamp_cover'):
            assert db.execute(f'select count(*) from {table} where id in (?, ?, ?)', (beta, loose, two)).fetchone() == (0,), table
        assert db.execute("select count(*) from songtable where fileurl = '/mnt/mmc/Music/Live/live.flac'").fetchone() == (2,)
    finally:
        s.stop()


def test_q2lib_delete_from_a_q2_playlist_takes_its_row_and_the_library_s_only_with_file(served, card):
    """Delete Song while a Q2 playlist plays (delete_playqueue_file's type 0xff13): deleteMusicFromPlaylist takes the
    song's row out of that playlist in stock's database.db (its fileurl, time and time_end, and the playlist's
    cd_num), and only with "Also delete source file" does the song leave the library and its file the card"""
    stock = card/'mnt/data/database.db'
    got = lines(served.sock, 'Q2LIB/1', 'delete 1 q2=0', 'song 1', 'delete 1 q2=0', 'delete 2 q2=0', 'playlist add q2=0 2',
                'delete 2 file q2=0', 'song 2', 'delete 1 q2=x', 'delete 1 q2=100', 'delete 1 file file', 'delete 1 q2=0 q2=0',
                want=12)
    assert got[1] == 'ok' and got[2].startswith('song id=1 title=Alpha '), got
    assert got[3:] == ['err none', 'err none', 'added q2=0 name=Gym', 'ok', 'err none', 'err argument', 'err argument',
                       'err argument', 'err argument'], got
    db = sqlite3.connect(stock)
    assert db.execute('select id, filename from playlist order by id').fetchall() == [(0, 'Gym')], \
        "both songs' rows out of Gym, its header kept"
    assert (card/'mnt/mmc/Music/Ann/First/01 Alpha.flac').exists(), 'without file: the library and the card as they were'
    assert not (card/'mnt/mmc/Music/Bob/b.mp3').exists(), 'with file: off the card'
    lib = sqlite3.connect(card/'mnt/data/vamp/library.db')
    assert lib.execute('select id from songtable where id in (1, 2)').fetchall() == [(1,)]


def test_q2lib_delete_from_a_q2_playlist_with_no_stock_database_is_none(binary, card):
    """a card whose stock database.db has no playlist table (or no file): no Q2 playlist holds the song"""
    s = Served(binary, card, no_stock=True)
    try:
        assert lines(s.sock, 'Q2LIB/1', 'delete 1 q2=0', 'song 1', want=3)[1:2] == ['err none']
        (card/'mnt/data/database.db').unlink()
        assert lines(s.sock, 'Q2LIB/1', 'delete 1 q2=0', want=2)[1:] == ['err none']
        assert not (card/'mnt/data/database.db').exists(), 'nothing made'
    finally:
        s.stop()


def test_q2lib_media_names_the_card_s_podcasts_and_audiobooks_folders(served, card):
    """Library's Podcasts and Audiobooks rows (patch/nav/chapters_streams_folders.c media_find): a top-level folder of
    the card of that name, case aside, the first readdir gives (a directory, or a type the filesystem does not say);
    a file of the name is none"""
    m = card/'mnt/mmc'
    assert lines(served.sock, 'Q2LIB/1', 'media', want=2)[1:] == ['ok']
    (m/'podcasts').mkdir()
    (m/'Audiobooks').write_text('not a folder')
    assert lines(served.sock, 'Q2LIB/1', 'media', want=3)[1:] == ['media kind=podcasts path=/mnt/mmc/podcasts', 'ok']
    (m/'Audiobooks').unlink()
    (m/'AudioBooks').mkdir()
    assert lines(served.sock, 'Q2LIB/1', 'media', 'media x', want=5)[1:] == [
        'media kind=podcasts path=/mnt/mmc/podcasts', 'media kind=audiobooks path=/mnt/mmc/AudioBooks', 'ok', 'err argument']


def test_q2lib_m3u_lists_a_folder_s_playlist_in_its_own_order(served, card):
    """Folder view's M3U row opened: the playlist's songs in the file's order, a relative line from the playlist's own
    folder (as the playlists folder's are), the library's songs only, paged as folder pages"""
    m = card/'mnt/mmc'
    (m/'Music/mix.m3u').write_text('﻿#EXTM3U\nBob/b.mp3\r\n/mnt/mmc/loose.wav\n# a note\nAnn\\First\\01 Alpha.flac\ngone.mp3\n')
    got = lines(served.sock, 'Q2LIB/1', 'm3u /mnt/mmc/Music/mix.m3u', want=5)[1:]
    assert [g.split(' title=')[1].split(' ')[0] for g in got[:3]] == ['Beta', 'loose', 'Alpha'] and got[3] == 'ok', got
    assert lines(served.sock, 'Q2LIB/1', 'm3u /mnt/mmc/Music/mix.m3u from=1 count=1', want=3)[1:] == [got[1], 'ok']
    assert lines(served.sock, 'Q2LIB/1', 'm3u /mnt/mmc/Music/none.m3u', 'm3u /mnt/mmc/Music/../x.m3u', 'm3u /tmp/x.m3u',
                 'm3u /mnt/mmc/Music/Bob/b.mp3', 'm3u', want=6)[1:] == ['err none'] + ['err argument'] * 4


def test_q2lib_folder_lists_a_folder_as_stock_s_folder_view_orders_it(binary, card):
    """Podcasts' Folder view (stock's toolsLoadDirectory, demo 0x5d4784, and its comparator 0x5c7234): folders, then
    M3U playlists, then whole files, then CUE tracks, one file's in its order; within each, a number at the same place
    after the same text (case kept) by its value, a leading number by its value, then the first byte's group (digits,
    the rest, then '{', '_', '(' last) and the text case aside. The order below is stock's, its comparator run under
    emulation on these names; the folders stock hides and other files are left out, and a song's folder is its own"""
    m = card/'mnt/mmc/Podcasts'
    for d in ('Season 2', 'season 10', 'Extras', '.hidden', 'lost+found'):
        (m/d).mkdir(parents=True)
    song(m/'Extras/deep.mp3')
    for n in ('Ep 2', 'Ep 10', 'Ep 02 b', '10 Intro', '9 Outro', '_bonus', '(live)', 'alpha', 'Beta'):
        song(m/f'{n}.mp3')
    (m/'best.m3u').write_text('Ep 2.mp3\n')
    (m/'._best.m3u').write_text('')
    (m/'notes.txt').write_text('not music')
    song(m/'live.flac', seconds=10)
    (m/'live.cue').write_bytes(CUE.encode())
    s = Served(binary, card)
    try:
        got = lines(s.sock, 'Q2LIB/1', 'folder /mnt/mmc/Podcasts', want=18)[1:]
        assert got[:4] == ['folder name=Extras path=/mnt/mmc/Podcasts/Extras', 'folder name=season%2010 path=/mnt/mmc/Podcasts/season%2010',
                           'folder name=Season%202 path=/mnt/mmc/Podcasts/Season%202', 'm3u name=best.m3u path=/mnt/mmc/Podcasts/best.m3u'], got
        assert [g.split(' title=')[1].split(' ')[0] for g in got[4:16]] == [
            '9%20Outro', '10%20Intro', 'alpha', 'Beta', 'Ep%2002%20b', 'Ep%202', 'Ep%2010', '_bonus', '(live)', 'One', 'Two', 'Three'], got
        assert all(g.startswith('song id=') for g in got[4:16]) and got[16] == 'ok', got
        assert lines(s.sock, 'Q2LIB/1', 'folder /mnt/mmc/Podcasts from=2 count=3', want=5)[1:] == got[2:5] + ['ok']
        assert lines(s.sock, 'Q2LIB/1', 'folder /mnt/mmc/Podcasts/Extras', want=3)[2] == 'ok'
        assert lines(s.sock, 'Q2LIB/1', 'folder /mnt/mmc/Nowhere', 'folder /mnt/mmc/Podcasts/../Music', 'folder /mnt/mmc/.hidden',
                     'folder /tmp', 'folder', want=6)[1:] == ['err none'] + ['err argument'] * 4
    finally:
        s.stop()


def test_q2lib_decades_and_a_decade_s_albums_as_today_s_years_page(binary, card):
    """Years (patch/library_lists.c era_menu, era_open_decade): albums told apart as Cover Flow does (ALBUM_GROUP: the
    name and album artist case aside, and with no album artist the folder), an album's year its tracks' latest, music
    alone (no podcasts folder), undated albums in none; a decade's albums by year, then name case aside, each
    with its song count and its first song (lowest disc, then track)"""
    m = card/'mnt/mmc/Music'
    song(m/'Hits/Cal/1.mp3', title='C1', artist='Cal', album='Hits', date='1994', track='2')
    song(m/'Hits/Cal/2.mp3', title='C2', artist='Cal', album='Hits', date='1991', track='1')
    song(m/'Hits/Dee/1.mp3', title='D1', artist='Dee', album='hits', date='1990')  # no album artist, its own folder: another album
    song(m/'Span/a.mp3', title='S1', artist='Eve', album='Span', album_artist='Eve', date='1999', track='1')
    song(m/'Span/more/b.mp3', title='S2', artist='Eve', album='span', album_artist='EVE', date='2003', track='2')  # one album: 2003
    song(m/'Abc/x.mp3', title='A1', artist='Fay', album='abc', album_artist='Fay', date='1995')
    song(m/'Undated/x.mp3', title='U1', artist='Gus', album='Undated', album_artist='Gus')
    song(card/'mnt/mmc/Podcasts/p.mp3', title='P1', artist='Hal', album='Pod', album_artist='Hal', date='1992')
    s = Served(binary, card)
    try:
        ids = dict(sqlite3.connect(card/'mnt/data/vamp/library.db').execute('select name, id from songtable'))
        assert 'P1' in ids, 'the scan takes it: only the Years lists leave it out'
        got = lines(s.sock, 'Q2LIB/1', 'decades', 'albums decade=1990', 'albums decade=2000', 'albums decade=1990 from=1 count=1',
                    'albums decade=1990 artist=dee', 'albums decade=1980', 'albums decade=1995', 'decades x', want=19)
        nineties = [f'album name=hits artist=Dee year=1990 songs=1 first={ids["D1"]}',
                    f'album name=Hits artist=Cal year=1994 songs=2 first={ids["C2"]}',
                    f'album name=abc artist=Fay year=1995 songs=1 first={ids["A1"]}',
                    'album name=Live artist=Sam year=1999 songs=1 first=1073741824']
        assert got[1:] == ['decade year=1990 albums=4', 'decade year=2000 albums=2', 'ok', *nineties, 'ok',
                           f'album name=First artist=Ann year=2001 songs=1 first={ids["Alpha"]}', f'album name=Span artist=Eve year=2003 songs=2 first={ids["S1"]}',
                           'ok', nineties[1], 'ok', nineties[0], 'ok', 'ok', 'err argument', 'err argument'], got
        # Play All (era_decade_songs, ordered): the albums in the page's order, each by disc, track and path
        got = lines(s.sock, 'Q2LIB/1', 'songs decade=2000', 'songs decade=1990 from=1 count=2', 'songs decade=1995',
                    'songs decade=1990 artist=Cal', want=10)
        titles = [g.split(' title=')[1].split(' ')[0] if g.startswith('song ') else g for g in got[1:]]
        assert titles == ['Alpha', 'S1', 'S2', 'ok', 'C2', 'C1', 'ok', 'err argument', 'err argument'], got
    finally:
        s.stop()


def test_q2lib_media_names_today_s_folder_root(served, card):
    """Folders' Folder Root (rows_settings.c root_read, root_dir): [Q2POD] FOLDERROOT naming a top-level folder of the
    card that is there; none, a dot-name, a path or a missing folder is the card itself"""
    m = card/'mnt/mmc'
    ini = card/'mnt/data/config.ini'
    for value, want in (('Music', ['media kind=root path=/mnt/mmc/Music']), (' Music \r', ['media kind=root path=/mnt/mmc/Music']),
                        ('Nowhere', []), ('.vamp', []), ('Music/Bob', []), ('', [])):
        ini.write_bytes(f'[SYSSET]\r\nFOLDERROOT=Other\r\n[Q2POD]\r\nFOLDERROOT={value}\r\n'.encode())
        assert lines(served.sock, 'Q2LIB/1', 'media', want=2 + len(want))[1:] == want + ['ok'], value
    assert (m/'Music').is_dir()


# A card scan held at a chosen point, so a delete lands inside it every run: preloaded into q2libd, it stops the scan
# when it reads the card's folder named Hold (walk's scandir, the old library attached and its new one half written) or
# when it renames the new library over the old (the old one written by then, closed), while ROOT/hold-<point> exists:
# it makes ROOT/held, then waits for ROOT/go.
HOLD_SHIM = r'''
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static int at(const char *point, const char *path, const char *tail) {
    size_t n = strlen(path), t = strlen(tail);
    char f[1200];
    snprintf(f, sizeof f, "%s/hold-%s", getenv("HOLD_ROOT"), point);
    if (n < t || strcmp(path + n - t, tail) || access(f, F_OK)) return 0;
    unlink(f);
    snprintf(f, sizeof f, "%s/held", getenv("HOLD_ROOT"));
    fclose(fopen(f, "w"));
    snprintf(f, sizeof f, "%s/go", getenv("HOLD_ROOT"));
    for (int i = 0; i < 6000 && access(f, F_OK); ++i) usleep(10000);
    return unlink(f), 1;
}
int scandir(const char *d, struct dirent ***e, int (*keep)(const struct dirent *),
            int (*cmp)(const struct dirent **, const struct dirent **)) {
    at("walk", d, "/Hold");
    return ((int (*)(const char *, struct dirent ***, int (*)(const struct dirent *),
                     int (*)(const struct dirent **, const struct dirent **)))dlsym(RTLD_NEXT, "scandir"))(d, e, keep, cmp);
}
int rename(const char *from, const char *to) {
    at("rename", to, "/vamp/library.db");
    return ((int (*)(const char *, const char *))dlsym(RTLD_NEXT, "rename"))(from, to);
}
'''


@pytest.fixture(scope='session')
def hold_shim(tmp_path_factory):
    d = tmp_path_factory.mktemp('hold')
    (d/'hold.c').write_text(HOLD_SHIM)
    subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-o', str(d/'hold.so'), str(d/'hold.c'), '-ldl'], check=True)
    return d/'hold.so'


@pytest.mark.parametrize('point', ['walk', 'rename'])
def test_q2lib_delete_during_a_scan_stays_deleted(binary, card, hold_shim, point):
    """docs/libd.md#delete-song: a scan that read the old library before a delete (a row copied, a file found again
    after it), or wrote its new one before it, must not bring the song back, under its id or a new one, when it renames
    its new library over the old; and a delete made while the scan reads the card is answered ok, not refused for the
    scan's hold on the old file: the deletes hold once the scan is written, the file removed with file gone"""
    import socket
    (card/'mnt/mmc/Music/Hold').mkdir(parents=True)  # after Music/Bob (Beta's row copied), before loose.wav (found again)
    s = Served(binary, card, env={'LD_PRELOAD': str(hold_shim), 'HOLD_ROOT': str(card)})
    try:
        lib = card/'mnt/data/vamp/library.db'
        ids = dict(sqlite3.connect(lib).execute('select name, id from songtable'))
        loose, beta = ids['loose'], ids['Beta']
        before = lib.stat().st_ino
        (card/f'hold-{point}').touch()
        s.p.send_signal(signal.SIGHUP)
        end = time.monotonic() + 30
        while not (card/'held').exists() and time.monotonic() < end:
            time.sleep(0.05)
        assert (card/'held').exists(), f'the scan never reached {point}'
        c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        c.connect(str(s.sock))
        c.settimeout(20)
        f = c.makefile('rw')
        f.write(f'Q2LIB/1\ndelete {loose}\ndelete {beta} file\n')
        f.flush()
        time.sleep(2.5)  # the deletes in, or waiting on the scan: past SQLite's 2 s wait for a lock
        (card/'go').touch()
        got = [f.readline().rstrip('\n') for _ in range(3)]
        c.close()
        assert got[1:] == ['ok', 'ok'], got
        while lib.stat().st_ino == before and time.monotonic() < end:
            time.sleep(0.05)
        assert lib.stat().st_ino != before, 'the scan never wrote its library'
        assert lines(s.sock, 'Q2LIB/1', f'song {loose}', f'song {beta}', want=3)[1:] == ['err none'] * 2, \
            'a delete the scan undid'
        assert not (card/'mnt/mmc/Music/Bob/b.mp3').exists() and (card/'mnt/mmc/loose.wav').exists()
        assert sqlite3.connect(lib).execute("select count(*) from songtable where id in (?, ?) or fileurl in"
                                            " ('/mnt/mmc/loose.wav', '/mnt/mmc/Music/Bob/b.mp3')", (loose, beta)).fetchone() == (0,), \
            'nor under a new id'
    finally:
        s.stop()


def test_q2lib_delete_s_file_needs_music_files(binary, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'music-files'])
    try:
        assert lines(s.sock, 'Q2LIB/1', 'delete 2 file', 'delete 3', want=3)[1:] == ['err permission', 'ok']
        assert (card/'mnt/mmc/Music/Bob/b.mp3').exists()
    finally:
        s.stop()


def test_q2lib_delete_needs_library_write(binary, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'library-write'])
    try:
        assert lines(s.sock, 'Q2LIB/1', 'delete 1', want=2)[1:] == ['err permission']
    finally:
        s.stop()


def test_q2lib_about_gives_the_file_its_format_and_size_and_a_server_song_s_copy(served, card):
    """About (patch/np_about.c): the path, the format, the depth and rate, the size and the average bit rate from it; a
    server song's offline copy, by catalogue.avail, and that copy's size"""
    alpha = card/'mnt/mmc/Music/Ann/First/01 Alpha.flac'
    size = alpha.stat().st_size
    got = lines(served.sock, 'Q2LIB/1', 'about 1', 'about 1073741824', want=3)
    assert got[1] == (f'about id=1 path=/mnt/mmc/Music/Ann/First/01%20Alpha.flac format=flac bits=16 rate=44100'
                      f' kbps={size * 8 // 1000} size={size} copy='), got
    assert got[2] == 'about id=1073741824 path=/mnt/mmc/.subsonic/cat/alb1/sid1.flac format=flac bits=0 rate=0 kbps=0 size=0 copy=', got
    beta = card/'mnt/mmc/Music/Bob/b.mp3'
    w = Watch(served.sock)  # catalogue.db's change in place, the line applied, told before about is asked
    (card/'mnt/mmc/.subsonic/catalogue.avail').write_text('sid1\t/mnt/mmc/Music/Bob/b.mp3\n')
    told = [w.read()]
    while told[-1] != 'changed catalogue' and told[-1]:
        told.append(w.read())
    w.c.close()
    assert told[-1] == 'changed catalogue', told
    got = lines(served.sock, 'Q2LIB/1', 'about 1073741824', want=2)
    n = beta.stat().st_size
    assert got[1] == (f'about id=1073741824 path=/mnt/mmc/.subsonic/cat/alb1/sid1.flac format=flac bits=0 rate=0'
                      f' kbps={n * 8 // 200 // 1000} size={n} copy=/mnt/mmc/Music/Bob/b.mp3'), got


def test_q2lib_refuses_a_caller_without_the_library_permission(binary, card):
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'library'])
    try:
        if os.getuid() == 0:
            pytest.skip('root may use every socket')
        assert lines(s.sock, 'Q2LIB/1') == ['err permission']
        if not conformance.socket_mode_kept(s.sock.parent):
            pytest.skip(conformance.MODE_NOT_KEPT)
        assert oct(s.sock.stat().st_mode & 0o777) == '0o660'
    finally:
        s.stop()


def test_q2lib_s_socket_is_never_open_to_all_between_its_bind_and_its_chmod(binary, card):
    """perm/q2perm.h q2perm_bind: q2libd started under umask 0 and held after its bind (Q2PERM_BIND_PAUSE), its
    lib.sock already owner-only there, then 0660"""
    pause = conformance.BindPause()
    s = Served(binary, card, env=pause.env, popen=pause.popen)
    try:
        (where, mode), = pause.seen()
        assert where == str(s.sock) and lines(s.sock, 'Q2LIB/1', 'caps', want=2)[1].startswith('caps '), 'listened on, past the chmod'
        if not conformance.socket_mode_kept(s.sock.parent):
            pytest.skip(conformance.MODE_NOT_KEPT)
        assert mode & 0o077 == 0, f'{where} was {oct(mode)} between its bind and its chmod'
        assert oct(s.sock.stat().st_mode & 0o777) == '0o660'
    finally:
        s.stop()


def test_q2lib_watch_tells_each_file_written_again(served, card):
    import socket
    last = scan_settled(served.sock)  # the first scan's lines told before this watch
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    c.connect(str(served.sock))
    c.settimeout(8)
    f = c.makefile('rw')
    f.write('Q2LIB/1\nwatch\n')
    f.flush()
    assert [f.readline().strip() for _ in range(2)] == ['Q2LIB/1 ok', 'ok']
    served.p.send_signal(signal.SIGHUP)  # a scan of both, its start and end around its files' changes
    got = [f.readline().strip() for _ in range(4)]
    assert got[0] == f'scan state=running last={last}' and got[3].startswith('scan state=idle last='), got
    assert sorted(got[1:3]) == ['changed catalogue', 'changed library'], got
    (card/'mnt/mmc/.subsonic/catalogue.avail').write_text('sid2\t/mnt/mmc/.subsonic/cache/sid2.mp3\n')  # an offline copy, in place
    assert f.readline().strip() == 'changed catalogue'
    c.close()


def test_q2lib_answers_while_a_scan_runs(served, card):
    import shutil
    m = card/'mnt/mmc/Many'
    m.mkdir()
    one = card/'mnt/mmc/Music/Ann/First/01 Alpha.flac'
    for i in range(3000):
        shutil.copyfile(one, m/f'{i:04}.flac')
    db = card/'mnt/data/vamp/library.db'
    before = db.stat().st_ino
    served.p.send_signal(signal.SIGHUP)
    t0, waits, during = time.monotonic(), [], 0
    while db.stat().st_ino == before and time.monotonic() - t0 < 60:  # asked again and again until the scan writes
        t = time.monotonic()
        got = lines(served.sock, 'Q2LIB/1', 'song 2', want=2)
        waits.append(time.monotonic() - t)
        during += db.stat().st_ino == before
        assert got[1].startswith('song id=2 title=Beta '), got
    scan = time.monotonic() - t0
    assert during >= 3, f'the scan ({scan:.1f} s, {during} answers in it) was too short to show anything'
    assert max(waits) < 0.5, f'an answer waited for the scan ({max(waits):.1f} s of a {scan:.1f} s scan)'


# ---- Update Library (docs/libd.md#update-library) ----

def scan_line(sock):
    """Q2LIB/1's scan answer as (state, last)"""
    import re
    got = lines(sock, 'Q2LIB/1', 'scan', want=2)[1]
    m = re.fullmatch(r'scan state=(idle|running) last=(\d+)', got)
    assert m, got
    return m[1], int(m[2])


def scan_settled(sock):
    """the service's first scan over, by its own answer: the last scan's time"""
    end = time.monotonic() + 30
    while (got := scan_line(sock))[0] == 'running' and time.monotonic() < end:
        time.sleep(0.1)
    assert got[0] == 'idle', 'the first scan never ended'
    return got[1]


def told_until_idle(w):
    """a watching connection's lines up to and with a scan's end"""
    told = [w.read()]
    while told[-1] and not told[-1].startswith('scan state=idle '):
        told.append(w.read())
    assert told[-1], told
    return told


def test_q2lib_scan_start_scans_the_card_again_and_watch_follows_it_to_its_end(binary, served, card):
    """Storage's Update Library: a new file read without a card change, the scan running then over on watch (its
    library's change told before its end), the time it ended served and kept across a restart with no card"""
    import socket as sk
    last0 = scan_settled(served.sock)
    assert last0 > 0, 'the first scan is a scan'
    song(card/'mnt/mmc/Music/New/n.flac', title='Gamma')
    w = Watch(served.sock)
    t0 = int(time.time())
    assert lines(served.sock, 'Q2LIB/1', 'scan start', want=2)[1] == f'scan state=running last={last0}'
    told = told_until_idle(w)
    w.c.close()
    assert told[0] == f'scan state=running last={last0}', told
    assert 'changed library' in told[1:-1], told
    last1 = int(told[-1].split('last=')[1])
    assert t0 <= last1 <= time.time() + 1, (t0, last1)
    assert scan_line(served.sock) == ('idle', last1)
    assert lines(served.sock, 'Q2LIB/1', 'search Gamma', want=2)[1].startswith('song id='), 'the new file not read'
    served.stop()
    (card/'proc/mounts').write_text('')  # no card: nothing scanned at the start
    p = subprocess.Popen([str(binary), '--root', str(card)], stderr=subprocess.DEVNULL)
    try:
        end, got = time.monotonic() + 30, None
        while got is None and time.monotonic() < end:
            try:
                got = lines(served.sock, 'Q2LIB/1', 'scan', 'scan start', want=3)[1:]
            except (OSError, sk.timeout):
                time.sleep(0.1)
        assert got == [f'scan state=idle last={last1}', 'err none'], 'the time kept; no card, no scan'
    finally:
        p.terminate()
        p.wait(10)


def test_q2lib_scan_start_while_a_scan_runs_is_not_doubled(binary, card, hold_shim):
    """a scan held at a card folder: scan start answered running and no second scan queued, the time the last
    ended scan's until this one ends"""
    (card/'mnt/mmc/Music/Hold').mkdir(parents=True)
    s = Served(binary, card, env={'LD_PRELOAD': str(hold_shim), 'HOLD_ROOT': str(card)})
    try:
        last0 = scan_settled(s.sock)
        w = Watch(s.sock)
        (card/'hold-walk').touch()
        while int(time.time()) <= last0:  # the time is whole seconds: this scan starts in a later one than last0
            time.sleep(0.05)
        assert lines(s.sock, 'Q2LIB/1', 'scan start', want=2)[1] == f'scan state=running last={last0}'
        assert w.read() == f'scan state=running last={last0}'
        assert lines(s.sock, 'Q2LIB/1', 'scan start', 'scan start', 'scan', want=4)[1:] == \
            [f'scan state=running last={last0}'] * 3, 'the time is the last ended scan\'s while one runs'
        (card/'go').touch()
        told = told_until_idle(w)
        w.c.close()
        assert not any(t.startswith('scan state=running') for t in told), told
        last1 = int(told[-1].split('last=')[1])
        assert last1 > last0 and scan_line(s.sock) == ('idle', last1), 'a second scan queued'
    finally:
        s.stop()


def test_q2lib_scan_start_needs_library_write(binary, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'library-write'])
    try:
        scan_settled(s.sock)
        assert lines(s.sock, 'Q2LIB/1', 'scan start', want=2)[1:] == ['err permission']
    finally:
        s.stop()


if __name__ == '__main__':
    sys.exit(pytest.main([__file__, '-q', '-p', 'no:cacheprovider']))


def test_a_cue_sheet_s_tracks_are_rows_of_its_file_and_the_file_is_listed_through_them(binary, card):
    """docs/libd.md#cue-sheets: a sheet whose FILE says .wav beside the .flac it was made into"""
    m = card/'mnt/mmc/Music/Live'
    song(m/'live.flac', seconds=10)
    (m/'live.cue').write_bytes(b'\xef\xbb\xbf' + CUE.encode())
    log = scan(binary, card)
    got = rows(card, "select name, songer, albumsonger, album, track, year, style, time, time_end from songtable"
                     " where fileurl = '/mnt/mmc/Music/Live/live.flac' order by time")
    assert got == [('One', 'Cee', 'Cee', 'Live', 1, 1999, 'Rock', 0, 4), ('Two', 'Dee', 'Cee', 'Live', 2, 1999, 'Rock', 4, 7),
                   ('Three', 'Cee', 'Cee', 'Live', 3, 1999, 'Rock', 7, 10)], got
    lengths = rows(card, Q2UI_SEC + " where fileurl = '/mnt/mmc/Music/Live/live.flac' order by time")
    assert lengths == [(4,), (3,), (3,)], "q2ui reads each track's length"
    assert 'card: 6 songs, 6 read' in log, log
    ids = rows(card, 'select id from songtable order by id')
    log = scan(binary, card)
    assert 'card: 6 songs, 0 read' in log and rows(card, 'select id from songtable order by id') == ids, 'kept, not read again'


def test_a_cue_sheet_with_no_audio_beside_it_adds_nothing(binary, card):
    m = card/'mnt/mmc/Music/Gone'
    m.mkdir(parents=True)
    (m/'gone.cue').write_text(CUE.replace('live.wav', 'gone.wav'))
    log = scan(binary, card)
    assert 'card: 3 songs' in log and 'gone.cue: no gone.wav beside it' in log, log


# ---- lyrics fetch: LRCLIB (docs/libd.md#lyrics-from-lrclib) ----
# A stand-in LRCLIB over HTTPS with a CA made for the run, as test/scrobd.py serves its stand-ins; never the real host.

import http.server  # noqa: E402
import json  # noqa: E402
import socket  # noqa: E402
import ssl  # noqa: E402
import threading  # noqa: E402
import urllib.parse  # noqa: E402

BOM = b'\xef\xbb\xbf'
# two opening credits around a blank line (onlinematch.c lrc_body cuts them), then the sung lines
SYNCED = '[00:00.50] Mix Engineer : Zed\n\n[00:00.70] Lyricist : Ida\n[00:01.00]Hello there\n[00:02.50]Göod night'
SAVED = BOM + '[00:01.00]Hello there\n[00:02.50]Göod night'.encode()


@pytest.fixture(scope='session')
def certs(tmp_path_factory):
    """a CA and a leaf for localhost it signs"""
    d = tmp_path_factory.mktemp('certs')
    o = lambda *a: subprocess.run(['openssl', *a], cwd=d, check=True, capture_output=True)  # noqa: E731
    o('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'ca.key', '-out', 'ca.pem', '-days', '2', '-subj', '/CN=Test CA')
    o('req', '-newkey', 'rsa:2048', '-nodes', '-keyout', 'leaf.key', '-out', 'leaf.csr', '-subj', '/CN=localhost')
    (d/'ext').write_text('subjectAltName=DNS:localhost\n')
    o('x509', '-req', '-in', 'leaf.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key', '-CAcreateserial', '-out', 'leaf.pem', '-days', '2', '-extfile', 'ext')
    return d


class Lrclib:
    """LRCLIB's /api/search on a local HTTPS port: each request's raw path, (track_name, artist_name) and headers kept;
    answered as self.answer says for that pair, else [] (none found), always chunked, as a real server may send it"""
    def __init__(self, certs):
        self.got, self.answer = [], {}
        outer = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'

            def do_GET(self):
                q = urllib.parse.parse_qs(urllib.parse.urlsplit(self.path).query, keep_blank_values=True)
                key = (q.get('track_name', [''])[0], q.get('artist_name', [''])[0])
                outer.got.append((self.path, key, dict(self.headers)))
                code, body = outer.answer.get(key, (200, '[]'))
                data = body.encode()
                self.send_response(code)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Transfer-Encoding', 'chunked')
                self.send_header('Connection', 'close')
                self.end_headers()
                for part in (data[:len(data) // 2], data[len(data) // 2:]):
                    if part:
                        self.wfile.write(b'%x\r\n' % len(part) + part + b'\r\n')
                self.wfile.write(b'0\r\n\r\n')
                self.close_connection = True

            def log_message(self, *a):
                pass
        self.srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(certs/'leaf.pem', certs/'leaf.key')
        self.srv.socket = ctx.wrap_socket(self.srv.socket, server_side=True)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        self.url = f'https://localhost:{self.srv.server_address[1]}/api/search'

    def keys(self):
        return [g[1] for g in self.got]


class Net:
    """Q2NET/1 (docs/platform/network.md): status as self.state and self.smart, each command kept; a wake makes the
    state wakes_to when given (Smart Wi-Fi's radio joining)"""
    def __init__(self, root, state='connected', smart=1, wakes_to=None):
        self.state, self.smart, self.wakes_to, self.got = state, smart, wakes_to, []
        (root/'run/vamp').mkdir(parents=True, exist_ok=True)
        self.srv = socket.socket(socket.AF_UNIX)
        self.srv.bind(str(root/'run/vamp/net.sock'))
        self.srv.listen(4)
        threading.Thread(target=self.serve, daemon=True).start()

    def serve(self):
        while True:
            c, _ = self.srv.accept()
            f = c.makefile('rw')
            for line in f:
                line = line.rstrip('\n')
                self.got.append(line)
                if line == 'wake' and self.wakes_to:
                    self.state = self.wakes_to
                f.write('Q2NET/1 ok\n' if line == 'Q2NET/1' else
                        f'status state={self.state} ssid=Home ip= smart={self.smart} held=0\n' if line == 'status' else 'ok\n')
                f.flush()
            c.close()


class Watch:
    """a Q2LIB/1 connection that has sent watch: ask() a command's first line, read() the next line"""
    def __init__(self, sock):
        self.c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.c.connect(str(sock))
        self.c.settimeout(30)
        self.f = self.c.makefile('rw')
        assert self.ask('Q2LIB/1') == 'Q2LIB/1 ok' and self.ask('watch') == 'ok'

    def ask(self, line):
        self.f.write(line + '\n')
        self.f.flush()
        return self.read()

    def read(self):
        return self.f.readline().rstrip('\n')


@pytest.fixture
def lyric_net(binary, card, certs):
    """start(...): q2libd served on the stand-in card with LRCLIB's stand-in as --lrclib and the run's CA as the image's
    CA file; returns (served, lrclib)"""
    lrc, started = Lrclib(certs), []

    def start(url=None, **kw):
        s = Served(binary, card, args=['--lrclib', url or lrc.url], certs=certs, **kw)
        started.append(s)
        return s, lrc
    yield start
    for s in started:
        s.stop()


def song_id(root, title):
    return rows(root, f"select id from songtable where name = '{title}'")[0][0]


def test_lyrics_fetch_saves_lrclib_s_first_synced_result_beside_the_song(lyric_net, card):
    served, lrc = lyric_net()
    lrc.answer[('Beta', 'Bob')] = (200, json.dumps([{'id': 7, 'trackName': 'Beta', 'syncedLyrics': None, 'plainLyrics': 'Plain only'},
                                                   {'id': 8, 'syncedLyrics': SYNCED}, {'id': 9, 'syncedLyrics': '[00:01.00]Later'}]))
    assert lines(served.sock, 'Q2LIB/1', 'lyrics 2', want=2)[1] == 'lyrics id=2 kind=plain source=tag lines=2', 'its tag, before'
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok', 'answered at once'
    assert w.read() == 'lyrics id=2 state=saved'
    side = card/'mnt/mmc/Music/Bob/b.lrc'
    assert side.read_bytes() == SAVED, 'UTF-8 with a BOM, the credits cut, the first result with synced lyrics'
    assert lrc.got[0][0] == '/api/search?track_name=Beta&artist_name=Bob' and lrc.keys() == [('Beta', 'Bob')]
    assert lrc.got[0][2]['User-Agent'].startswith('Vamp')
    assert not [p for p in side.parent.iterdir() if p.name.endswith('.part')]
    assert lines(served.sock, 'Q2LIB/1', 'lyrics 2', want=5)[1:] == [
        'lyrics id=2 kind=line source=file lines=2', 'line at=1000 text=Hello%20there words=', 'line at=2500 text=Göod%20night words=',
        'ok'], 'a later lyrics ID finds the sidecar'


def test_lyrics_fetch_asks_again_without_accents(lyric_net, card):
    song(card/'mnt/mmc/Music/Cleo/s.flac', title='Smørrebrød', artist='Åse Łukas', album='Fourth')
    served, lrc = lyric_net()
    lrc.answer[('Smorrebrod', 'Ase Lukas')] = (200, json.dumps([{'syncedLyrics': '[00:01.00]Plain names'}]))
    w = Watch(served.sock)
    n = song_id(card, 'Smørrebrød')
    assert w.ask(f'lyrics fetch {n}') == 'ok' and w.read() == f'lyrics id={n} state=saved'
    assert lrc.keys() == [('Smørrebrød', 'Åse Łukas'), ('Smorrebrod', 'Ase Lukas')]
    assert lrc.got[0][0] == '/api/search?track_name=Sm%C3%B8rrebr%C3%B8d&artist_name=%C3%85se%20%C5%81ukas'
    assert (card/'mnt/mmc/Music/Cleo/s.lrc').read_bytes() == BOM + b'[00:01.00]Plain names'


def test_lyrics_fetch_with_no_synced_result_is_none_and_keeps_a_sidecar(lyric_net, card):
    served, lrc = lyric_net()
    lrc.answer[('Alpha', 'Ann')] = (200, json.dumps([{'syncedLyrics': None, 'plainLyrics': 'Only plain'},
                                                    {'syncedLyrics': '[00:00.50] Producer : Max\n'}]))
    side = card/'mnt/mmc/Music/Ann/First/01 Alpha.lrc'
    before = side.read_bytes()
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 1') == 'ok' and w.read() == 'lyrics id=1 state=none', 'plain only, or credits alone, is none'
    assert w.ask('lyrics fetch 3') == 'ok' and w.read() == 'lyrics id=3 state=none'
    assert lrc.keys() == [('Alpha', 'Ann'), ('loose', '')]
    assert side.read_bytes() == before and not (card/'mnt/mmc/loose.lrc').exists()


def test_lyrics_fetch_when_wi_fi_is_off_is_offline(lyric_net, card):
    served, lrc = lyric_net()
    net = Net(card, state='off', smart=0)
    lrc.answer[('Beta', 'Bob')] = (200, json.dumps([{'syncedLyrics': SYNCED}]))
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok' and w.read() == 'lyrics id=2 state=offline'
    assert lrc.got == [] and 'status' in net.got and 'wake' not in net.got
    assert not (card/'mnt/mmc/Music/Bob/b.lrc').exists()


def test_lyrics_fetch_wakes_smart_wi_fi_s_radio_and_waits_for_it(lyric_net, card):
    served, lrc = lyric_net()
    net = Net(card, state='off', smart=1, wakes_to='connected')
    lrc.answer[('Beta', 'Bob')] = (200, json.dumps([{'syncedLyrics': SYNCED}]))
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok' and w.read() == 'lyrics id=2 state=saved'
    assert 'wake' in net.got and any(g.startswith('hold ') for g in net.got), 'woken, then held while it asks'
    assert (card/'mnt/mmc/Music/Bob/b.lrc').read_bytes() == SAVED


def test_lyrics_fetch_lrclib_unreachable_is_offline(lyric_net, card):
    served, _ = lyric_net(url='https://localhost:1/api/search')
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok' and w.read() == 'lyrics id=2 state=offline'


def test_lyrics_fetch_lrclib_busy_is_asked_three_times_then_busy(lyric_net, card):
    served, lrc = lyric_net()
    lrc.answer[('Beta', 'Bob')] = (503, '{"code":503,"name":"ServerOverloaded","message":"Try again"}')
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok' and w.read() == 'lyrics id=2 state=busy'
    assert lrc.keys() == [('Beta', 'Bob')] * 3


def test_lyrics_fetch_into_a_read_only_folder_is_unwritable(lyric_net, card):
    if os.getuid() == 0:
        pytest.skip('root writes any folder')
    served, lrc = lyric_net()
    lrc.answer[('Beta', 'Bob')] = (200, json.dumps([{'syncedLyrics': SYNCED}]))
    folder = card/'mnt/mmc/Music/Bob'
    folder.chmod(0o555)
    try:
        w = Watch(served.sock)
        assert w.ask('lyrics fetch 2') == 'ok' and w.read() == 'lyrics id=2 state=unwritable'
        assert sorted(p.name for p in folder.iterdir()) == ['b.mp3']
    finally:
        folder.chmod(0o755)


def cleo_album(card, sidecar=True):
    m = card/'mnt/mmc/Music/Cleo/Third'
    for n, t in enumerate(['One', 'Two', 'Three'], 1):
        song(m/f'{n}.flac', title=t, artist='Cleo', album='Third', track=str(n))
    if sidecar:
        (m/'1.lrc').write_text('[00:01.00]Had it\n')
    return m


def test_lyrics_fetch_album_asks_for_each_song_of_the_album(lyric_net, card):
    m = cleo_album(card)
    song(card/'mnt/mmc/Music/Dee/x.flac', title='Two', artist='Dee', album='Third')  # another artist's Third
    served, lrc = lyric_net()
    lrc.answer[('Two', 'Cleo')] = (200, json.dumps([{'syncedLyrics': SYNCED}]))
    ids = [song_id(card, t) for t in ('One', 'Three')]
    two = rows(card, "select id from songtable where name = 'Two' and songer = 'Cleo'")[0][0]
    w = Watch(served.sock)
    assert w.ask('lyrics fetch album=third artist=CLEO') == 'ok'
    assert [w.read() for _ in range(4)] == [f'lyrics id={ids[0]} state=had', f'lyrics id={two} state=saved',
                                            f'lyrics id={ids[1]} state=none',
                                            'lyrics album=third artist=CLEO state=done saved=1 none=1 had=1 failed=0']
    assert lrc.keys() == [('Two', 'Cleo'), ('Three', 'Cleo')], 'in track order, a song with a sidecar left as it is'
    assert (m/'1.lrc').read_text() == '[00:01.00]Had it\n' and (m/'2.lrc').read_bytes() == SAVED and not (m/'3.lrc').exists()


def test_lyrics_fetch_album_ends_after_two_songs_unanswered(lyric_net, card):
    cleo_album(card, sidecar=False)
    served, _ = lyric_net(url='https://localhost:1/api/search')
    ids = [song_id(card, t) for t in ('One', 'Two', 'Three')]
    w = Watch(served.sock)
    assert w.ask('lyrics fetch album=Third') == 'ok'
    assert [w.read() for _ in range(4)] == [*(f'lyrics id={i} state=offline' for i in ids),
                                            'lyrics album=Third artist= state=offline saved=0 none=0 had=0 failed=2']


def test_lyrics_fetch_a_second_while_one_runs_waits_its_turn(lyric_net, card):
    served, lrc = lyric_net()
    lrc.answer[('Beta', 'Bob')] = (200, json.dumps([{'syncedLyrics': SYNCED}]))
    w = Watch(served.sock)
    assert w.ask('lyrics fetch 2') == 'ok' and w.ask('lyrics fetch 3') == 'ok'
    assert [w.read() for _ in range(2)] == ['lyrics id=2 state=saved', 'lyrics id=3 state=none']


def test_lyrics_fetch_needs_the_library_write_permission(lyric_net, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    served, lrc = lyric_net(perms=[p for p in conformance.PERMISSIONS if p != 'library-write'])
    assert lines(served.sock, 'Q2LIB/1', 'lyrics fetch 2', 'lyrics 1', want=4)[1:] == [
        'err permission', 'lyrics id=1 kind=word source=file lines=3', 'line at=1000 text=Hello%20world words=1000:0,1500:6'], \
        'refused, the connection kept for reading'
    time.sleep(0.5)
    assert lrc.got == []


# ---- lyrics ID for a server song: its app's server (docs/libd.md#lyrics-from-a-server) ----
# A stand-in Subsonic server over HTTPS with the run's CA, its account, songs and lyrics all made up; never a real one.

import hashlib  # noqa: E402

PASSWORD = 'made-up-pass'
Q2APP = 'name=Subsonic\ncatalogue=1\nlyrics=1\noffline=1\n'


def sign_in(root, server, app='subsonic', q2app=Q2APP, **creds):
    """the app signed in as q2-subsonic keeps it (its internal/creds: JSON of Server, User and Password or APIKey), its
    q2app on the card"""
    d = root/'mnt/mmc'/f'.{app}'
    (d/'credentials').write_text(json.dumps(creds or {'Server': server, 'User': 'sam', 'Password': PASSWORD}))
    (d/'q2app').write_text(q2app)


class Subsonic:
    """A Subsonic server's /rest/ calls under /music, on a local port (HTTPS with certs, else plain http on host): each
    request's call and query kept in self.got. getOpenSubsonicExtensions lists self.ext (None: a plain Subsonic server
    that has no such call, 404); getLyricsBySongId answers self.lyrics[id] (structuredLyrics), [] for none, after
    self.delay seconds; getLyrics answers self.plain[(artist, title)]. A request whose sign-in is not sam's token or
    self.key is refused, status failed, code 40."""
    def __init__(self, certs=None, host='127.0.0.1'):
        self.got, self.ext, self.lyrics, self.plain, self.delay, self.key = [], ['songLyrics'], {}, {}, 0, 'made-up-key'
        outer = self

        class H(http.server.BaseHTTPRequestHandler):
            protocol_version = 'HTTP/1.1'

            def do_GET(self):
                u = urllib.parse.urlsplit(self.path)
                q = {k: v[0] for k, v in urllib.parse.parse_qs(u.query, keep_blank_values=True).items()}
                call = u.path.removeprefix('/music/rest/')
                outer.got.append((u.path, call, q))
                signed = (q.get('apiKey') == outer.key and 'u' not in q) or (
                    q.get('u') == 'sam' and q.get('t') == hashlib.md5((PASSWORD + q.get('s', '')).encode()).hexdigest())
                code, r = 200, {'status': 'ok', 'version': '1.16.1'}
                if call == 'getOpenSubsonicExtensions' and outer.ext is not None:
                    r['openSubsonicExtensions'] = [{'name': n, 'versions': [1]} for n in outer.ext]
                elif call == 'getOpenSubsonicExtensions' or not u.path.startswith('/music/rest/'):
                    code, r = 404, None
                elif not signed:
                    r = {'status': 'failed', 'version': '1.16.1', 'error': {'code': 40, 'message': 'Wrong username or password'}}
                elif call == 'getLyricsBySongId':
                    time.sleep(outer.delay)
                    r['lyricsList'] = {'structuredLyrics': outer.lyrics.get(q.get('id'), [])}
                elif call == 'getLyrics':
                    text = outer.plain.get((q.get('artist'), q.get('title')))
                    r['lyrics'] = {'artist': q.get('artist'), 'title': q.get('title'), 'value': text} if text else {}
                else:
                    r = {'status': 'failed', 'version': '1.16.1', 'error': {'code': 70, 'message': 'Not found'}}
                data = json.dumps({'subsonic-response': r}).encode() if r else b'404 page not found'
                self.send_response(code)
                self.send_header('Content-Type', 'application/json')
                self.send_header('Content-Length', str(len(data)))
                self.send_header('Connection', 'close')
                self.end_headers()
                self.wfile.write(data)
                self.close_connection = True

            def log_message(self, *a):
                pass
        self.srv = http.server.ThreadingHTTPServer((host, 0), H)
        if certs:
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certs/'leaf.pem', certs/'leaf.key')
            self.srv.socket = ctx.wrap_socket(self.srv.socket, server_side=True)
        threading.Thread(target=self.srv.serve_forever, daemon=True).start()
        port = self.srv.server_address[1]
        self.url = f'https://localhost:{port}/music/' if certs else f'http://{host}:{port}/music/'

    def calls(self):
        return [g[1] for g in self.got]


SERVER_SONG, OTHER_SONG = 0x40000000, 0x40000001


def test_server_lyrics_synced_over_unsynced_with_its_offset(served, card):
    """docs/libd.md#lyrics-from-a-server: OpenSubsonic's getLyricsBySongId, its synced lyrics before its unsynced ones,
    the offset taken off each start as q2-subsonic writes its .lrc ([mm:ss.xx]), a line's own line break a space"""
    s = served.server
    net = Net(card)
    s.lyrics['sid1'] = [{'synced': False, 'line': [{'value': 'Plain first'}]},
                        {'synced': True, 'offset': 200, 'line': [{'start': 1000, 'value': 'One'}, {'start': 2505, 'value': 'Two\r\nhalves'},
                                                                 {'start': 100, 'value': 'Before'}]}]
    want = [f'lyrics id={SERVER_SONG} kind=line source=server lines=3', 'line at=0 text=Before words=',
            'line at=800 text=One words=', 'line at=2300 text=Two%20halves words=', 'ok']
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=6)[1:] == want
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=6)[1:] == want, 'asked again, the same'
    assert s.calls() == ['getOpenSubsonicExtensions', 'getLyricsBySongId', 'getLyricsBySongId'], 'its calls learned once'
    ext, ask = s.got[0][2], s.got[1][2]
    assert not {'u', 't', 's', 'apiKey'} & set(ext), 'the extensions asked with no sign-in, as a public call'
    assert ask['id'] == 'sid1' and ask['u'] == 'sam' and ask['v'] == '1.13.0' and ask['c'] == 'q2-subsonic' and ask['f'] == 'json'
    assert ask['t'] == hashlib.md5((PASSWORD + ask['s']).encode()).hexdigest() and ask['s'] != s.got[2][2]['s'], 'a token, a new salt each time'
    assert PASSWORD not in json.dumps(s.got), 'the password itself never sent'
    assert any(g.startswith('hold ') for g in net.got), 'Wi-Fi held while it asks'


def test_server_lyrics_from_a_plain_subsonic_server_s_getlyrics(served, card):
    s = served.server
    s.ext = None
    s.plain[('Sam', 'Server\tSong')] = 'First line\r\nSecond line\n\n'
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=5)[1:] == [
        f'lyrics id={SERVER_SONG} kind=plain source=server lines=2', 'line at=-1 text=First%20line words=',
        'line at=-1 text=Second%20line words=', 'ok']
    assert s.calls() == ['getOpenSubsonicExtensions', 'getLyrics'] and s.got[1][2]['artist'] == 'Sam'
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none', 'none for the other song'


def test_server_lyrics_with_an_api_key(served, card):
    s = served.server
    sign_in(card, s.url, Server=s.url, User='sam', APIKey=s.key)
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == f'lyrics id={SERVER_SONG} kind=line source=server lines=2'
    ask = s.got[-1][2]
    assert ask['apiKey'] == s.key and not {'u', 't', 's'} & set(ask), 'the key alone (u must not go with it)'


def test_server_lyrics_none(served, card):
    """err none: the server has none, the app has no lyrics=1, a sign-in that is not one, a server at plain http:// that
    is no private address; none of the last three asks anything"""
    s = served.server
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none'
    assert s.calls() == ['getOpenSubsonicExtensions', 'getLyricsBySongId']
    plain = Subsonic()
    for q2app, creds in [('name=Subsonic\ncatalogue=1\n', {}), (Q2APP, {'Server': s.url}),
                         (Q2APP, {'Server': plain.url, 'User': 'sam', 'Password': PASSWORD})]:
        sign_in(card, s.url, q2app=q2app, **creds)
        assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err none', (q2app, creds)
    assert len(s.got) == 2 and plain.got == []


def test_server_lyrics_from_a_private_address_over_plain_http(binary, card, certs):
    """q2-subsonic's rule: plain http:// only to a private IPv4 address (RFC 1918)"""
    import ipaddress
    try:
        ip = socket.gethostbyname(socket.gethostname())
    except OSError:
        ip = ''
    if not ip or not ipaddress.ip_address(ip).is_private or ipaddress.ip_address(ip).is_loopback:
        pytest.skip('this machine has no private IPv4 address of its own to serve on')
    served = Served(binary, card, certs=certs)
    try:
        plain = Subsonic(host=ip)
        plain.lyrics['sid1'] = [{'synced': True, 'line': [{'start': 1000, 'value': 'Near'}]}]
        sign_in(card, plain.url)
        assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=3)[1:] == [
            f'lyrics id={SERVER_SONG} kind=line source=server lines=1', 'line at=1000 text=Near words=']
    finally:
        served.stop()


def test_server_lyrics_offline(served, card):
    s = served.server
    net = Net(card, state='off', smart=0)
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err offline', 'Wi-Fi off'
    assert s.got == [] and 'wake' not in net.got
    net.state = 'connected'
    sign_in(card, 'https://localhost:1/music')
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err offline', 'the server unreachable'


def test_server_lyrics_trust_mozilla_s_roots_not_only_vamp_s_few(served, card):
    """a server's certificate is checked against the image's whole Mozilla bundle (/etc/ssl/certs/ca-certificates.crt):
    a root outside /etc/scrobble-ca.pem's few is trusted, and one in neither is offline"""
    (card/'etc/scrobble-ca.pem').write_bytes((ROOT/'assets/scrobble-ca.pem').read_bytes())
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == f'lyrics id={SERVER_SONG} kind=line source=server lines=2'
    (card/'etc/ssl/certs/ca-certificates.crt').write_bytes((ROOT/'assets/mozilla-ca.pem').read_bytes())
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err offline', 'a root in neither'


def none_key(server, user='sam'):
    """q2-subsonic's acctDir: the account's part of a lyrics-none.txt line, from the credentials' Server and User"""
    return hashlib.sha1(f'{server}\0{user}'.encode()).hexdigest()[:8]


def test_server_lyrics_none_remembered_for_30_days_in_q2_subsonic_s_file(served, card):
    """docs/libd.md#lyrics-from-a-server: a song the server had none for is a line of .subsonic/lyrics-none.txt,
    "<account> <id> <unix seconds>" as q2-subsonic keeps it, and is not asked again for 30 days; a line q2-subsonic
    wrote counts the same, an older one is asked again, another account's is not this one's"""
    s, f = served.server, card/'mnt/mmc/.subsonic/lyrics-none.txt'
    url = s.url  # the credentials' Server as written, as q2-subsonic hashes it
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none'
    key, at = f.read_text().split('\n')[0].rsplit(' ', 1)
    assert key == f'{none_key(url)} sid2' and abs(int(at) - time.time()) < 60
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none'
    assert s.calls() == ['getOpenSubsonicExtensions', 'getLyricsBySongId'], 'asked once'
    f.write_text(f'{none_key(url)} sid1 {int(time.time()) - 3600}\n{none_key(url)} sid2 {int(time.time()) - 31 * 86400}\n')
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err none', "q2-subsonic's line"
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none'
    assert s.calls()[2:] == ['getLyricsBySongId'] and f.read_text().count(' sid2 ') == 2, '31 days old: asked and kept again'
    f.write_text(f'{none_key(url, "ann")} sid1 {int(time.time())}\n')
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == f'lyrics id={SERVER_SONG} kind=line source=server lines=2'


def test_server_lyrics_none_file_kept_to_5000_songs(served, card):
    """lyrics-none.txt gets a line added while it holds under a quarter more than 5000 lines, then is written again
    whole: lines past 30 days dropped, the newest 5000 kept, newest first, as q2-subsonic's lyricsNoneAdd"""
    s, f = served.server, card/'mnt/mmc/.subsonic/lyrics-none.txt'
    k, now = none_key(s.url), int(time.time())
    f.write_text(''.join(f'{k} old{i} {now - 40 * 86400}\n' for i in range(1000)) +
                 ''.join(f'{k} new{i} {now - 6000 + i}\n' for i in range(5249)))
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {OTHER_SONG}', want=2)[1] == 'err none'
    assert len(f.read_text().splitlines()) == 6250, 'a line added under the limit'
    s.lyrics.pop('sid1')
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=2)[1] == 'err none'
    got = f.read_text().splitlines()
    assert len(got) == 5000 and not any(' old' in g for g in got), 'past 30 days gone, the newest 5000 kept'
    assert {g.rsplit(' ', 1)[0] for g in got[:2]} == {f'{k} sid1', f'{k} sid2'}, 'newest first'
    assert got[-1] == f'{k} new251 {now - 6000 + 251}' and not any(' new250 ' in g for g in got)


def test_server_lyrics_keep_the_socket_answering(served, card):
    """the server asked on a thread of its own: another connection answered meanwhile, and the asking connection's next
    command after its lyrics, in order"""
    s = served.server
    s.delay = 3
    a = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    a.connect(str(served.sock))
    a.settimeout(15)
    f = a.makefile('rw')
    f.write(f'Q2LIB/1\nlyrics {SERVER_SONG}\nsong 2\n')
    f.flush()
    assert f.readline().strip() == 'Q2LIB/1 ok'
    time.sleep(0.5)
    t = time.monotonic()
    assert lines(served.sock, 'Q2LIB/1', 'song 1', want=2)[1].startswith('song id=1 title=Alpha ')
    assert time.monotonic() - t < 0.5, 'another connection waited for the server'
    got = [f.readline().strip() for _ in range(5)]
    a.close()
    assert got[0] == f'lyrics id={SERVER_SONG} kind=line source=server lines=2' and got[3] == 'ok'
    assert got[4].startswith('song id=2 title=Beta '), 'the next command answered after the lyrics'


def test_server_lyrics_an_offline_copy_s_own_first(served, card):
    """a server song with an offline copy on the card (servermeta's local) answers from the copy's sidecar, as today's
    firmware finds the .lrc q2-subsonic wrote beside it, and asks the server nothing"""
    copy = card/'mnt/mmc/.subsonic/stream/sid1.flac'
    song(copy)
    copy.with_suffix('.lrc').write_text('[00:03.00]From the copy\n')
    (card/'mnt/mmc/.subsonic/catalogue.avail').write_text('sid1\t/mnt/mmc/.subsonic/stream/sid1.flac\n')
    end = time.monotonic() + 10
    while time.monotonic() < end and not any(r[0] == SERVER_SONG and r[3] for r in meta(card)):
        time.sleep(0.2)
    assert lines(served.sock, 'Q2LIB/1', f'lyrics {SERVER_SONG}', want=4)[1:] == [
        f'lyrics id={SERVER_SONG} kind=line source=file lines=1', 'line at=3000 text=From%20the%20copy words=', 'ok']
    assert served.server.got == []


def search_card(card):
    """songs for Search's rules: titles in the title order's cases, an artist, an album and an album artist holding
    "love", and a podcast"""
    m = card/'mnt/mmc/Music/S'
    for n, (title, tags) in enumerate([('The Love Song', {}), ('Track 10 love', {}), ('Track 9 love', {}), ('10 Loves', {}),
                                        ('9 Lovers', {}), ('Abc', {'artist': 'Lovebird'}), ('Def', {'artist': 'LOVEBIRD'}),
                                        ('Xyz', {'artist': 'Zed', 'album': 'Love Album', 'album_artist': 'Zed'}),
                                        ('Uvw', {'artist': 'Yan', 'album': 'love album'}),
                                        ('Pqr', {'artist': 'Pat', 'album': 'P', 'album_artist': 'Lovejoy'})]):
        song(m/f'{n}.flac', title=title, **tags)
    song(card/'mnt/mmc/Podcasts/love.mp3', title='love pod', artist='Love Host', album='Love Pod')


def test_q2lib_search_is_today_s_search_in_the_library_s_title_order(binary, card):
    """patch/search_strip.c ss_filter over the music (all_songs of LIBRARY_MUSIC, stock's title order): a song whose
    title, artist or album holds the text, not its album artist, in the title order (stock's 0x5cc870 with
    ringnav_sort_key: the article skipped, a leading number as text, a number after the same words by its value); the
    Artists tab's song artists and the Albums tab's album names holding it, one a name case aside, A to Z, music alone"""
    search_card(card)
    s = Served(binary, card)
    try:
        titles = lambda got: [g.split(' title=')[1].split(' ')[0] for g in got if g.startswith('song ')]
        got = lines(s.sock, 'Q2LIB/1', 'search love', want=11)[1:]
        assert titles(got) == ['10%20Loves', '9%20Lovers', 'Abc', 'Def', 'The%20Love%20Song', 'Track%209%20love', 'Track%2010%20love',
                               'Uvw', 'Xyz'] and got[-1] == 'ok', got
        assert titles(lines(s.sock, 'Q2LIB/1', 'search love from=2 count=2', want=4)[1:]) == ['Abc', 'Def']
        got = lines(s.sock, 'Q2LIB/1', 'artists name=love', 'artists name=LOVEJOY', 'artists name=host', want=5)[1:]
        assert got == ['artist name=LOVEBIRD albums=0 songs=2', 'ok', 'ok', 'ok'], got
        ids = dict(sqlite3.connect(card/'mnt/data/vamp/library.db').execute('select name, id from songtable'))
        got = lines(s.sock, 'Q2LIB/1', 'albums name=LOVE', 'albums name=pod', 'albums name=x artist=Zed', 'artists name=', want=6)[1:]
        assert got == [f'album name=love%20album artist=Yan year=0 songs=2 first={ids["Uvw"]}', 'ok', 'ok', 'err argument', 'err argument'], got
    finally:
        s.stop()


def answer(sock, line):
    """line's answer, its lines up to and with its ok or err"""
    import socket
    c = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    c.connect(str(sock))
    c.settimeout(20)
    f = c.makefile('rw')
    f.write(f'Q2LIB/1\n{line}\n')
    f.flush()
    try:
        assert f.readline() == 'Q2LIB/1 ok\n'
        got = []
        while not got or not (got[-1] == 'ok' or got[-1].startswith('err')):
            got.append(f.readline().rstrip('\n'))
            assert got[-1], f'{line}: the connection ended: {got}'
        return got
    finally:
        c.close()


def offered(got):
    """search-next's next lines as [(CHAR decoded to bytes, n)], checked in their order (most first, ties by CHAR)"""
    assert got[-1] == 'ok', got
    out = [(urllib.parse.unquote_to_bytes(re.fullmatch(r'next c=(\S+) n=(\d+)', g)[1]), int(g.split('n=')[1])) for g in got[:-1]]
    assert out == sorted(out, key=lambda e: (-e[1], e[0])), got
    return out


def found(sock, text):
    """the songs `search TEXT` finds, every page"""
    got = answer(sock, f'search {urllib.parse.quote(text, safe="")} count=500')
    assert got[-1] == 'ok', got
    return len(got) - 1


def test_q2lib_search_for_the_word_next_is_an_ordinary_search(binary, card):
    """`search next` is a search for the word "next" like any other (the letter strip's verb is `search-next`): a song
    titled with it found, one without it not, in any case and as the start of a longer text"""
    m = card/'mnt/mmc/Music/X'
    song(m/'0.flac', title='Next To Me')
    song(m/'1.flac', title='Other')
    s = Served(binary, card)
    try:
        got = answer(s.sock, 'search next')
        assert len(got) == 2 and got[0].startswith('song ') and got[-1] == 'ok', got
        assert got[0].split(' title=')[1].split(' ')[0] == 'Next%20To%20Me', got
        assert answer(s.sock, 'search NEXT') == got
        assert answer(s.sock, 'search next%20to') == got
    finally:
        s.stop()


def test_q2lib_search_next_offers_each_character_that_still_finds_a_song(binary, card):
    """Search's letter strip: after TEXT, each character with which `search` would still find a song, its count those
    songs, a to z for A to Z, a space among them; by title, artist and album only (Pqr's album artist Lovejoy offers
    no j), music only (the podcast's Love Host and Love Pod offer no more spaces), TEXT itself case aside"""
    search_card(card)
    s = Served(binary, card)
    try:
        want = ['next c=%20 n=3', 'next c=b n=2', 'next c=r n=1', 'next c=s n=1', 'ok']
        assert answer(s.sock, 'search-next love') == want
        assert answer(s.sock, 'search-next LoVe') == want
        assert answer(s.sock, 'search-next love%20') == ['next c=a n=2', 'next c=s n=1', 'ok']
        assert answer(s.sock, 'search-next lovej') == ['ok'], 'an album artist is not searched'
        assert answer(s.sock, 'search-next love song') == ['err argument']
        for text in ('', 'lov', 'love', 'o', 't'):
            got = offered(answer(s.sock, f'search-next {urllib.parse.quote(text, safe="")}'))
            assert got, text
            for ch, n in got:
                assert found(s.sock, text + ch.decode()) == n, (text, ch, n)
            for ch in {chr(i) for i in range(0x20, 0x7f)} - {c.decode() for c, _ in got} - set('ABCDEFGHIJKLMNOPQRSTUVWXYZ'):
                assert found(s.sock, text + ch) == 0, f'{text!r} then {ch!r} finds a song and is not offered'
    finally:
        s.stop()


def test_q2lib_search_next_every_place_once_a_song_and_whole_utf8(binary, card):
    """each place the text is, not the first alone (Mama Mia: m and a space), a song counted once however many of its
    fields offer a character (Zo Love Song's title and album: a space), a UTF-8 character whole and its case kept (é, É)"""
    m = card/'mnt/mmc/Music/N'
    for n, tags in enumerate([{'title': 'Mama Mia'}, {'title': 'Café'}, {'title': 'CAFÉ Noir'},
                              {'title': 'Zo Love Song', 'album': 'Zo Love Two', 'artist': 'Zo Lovelace'}]):
        song(m/f'{n}.flac', **tags)
    song(card/'mnt/mmc/Podcasts/mama.mp3', title='Mama Pod')
    s = Served(binary, card)
    try:
        assert answer(s.sock, 'search-next ma') == ['next c=%20 n=1', 'next c=m n=1', 'ok']
        assert answer(s.sock, 'search-next caf') == ['next c=É n=1', 'next c=é n=1', 'ok']  # Vamp API 1's encoding leaves UTF-8 as it is
        assert answer(s.sock, 'search-next zo%20love') == ['next c=%20 n=1', 'next c=l n=1', 'ok']
        assert found(s.sock, 'zo love ') == 1 and found(s.sock, 'café') == 1
    finally:
        s.stop()


def test_q2lib_search_next_walks_a_bounded_number_of_songs_and_says_so(binary, card):
    """--next-max 2: two of the nine songs holding love walked, the answer's cut line saying so before its ok; a text
    fewer songs hold than that has none"""
    search_card(card)
    s = Served(binary, card, args=('--next-max', '2'))
    try:
        got = answer(s.sock, 'search-next love')
        assert got[-2:] == ['cut walked=2', 'ok'], got
        assert all(int(g.split('n=')[1]) <= 2 for g in got[:-2]) and 0 < len(got) - 2 <= 2 * 3, got
        assert answer(s.sock, 'search-next love%20s') == ['next c=o n=1', 'ok']
    finally:
        s.stop()


def test_q2lib_search_next_over_ten_thousand_songs(binary, card):
    """the cost (docs/libd.md#search-next): 10,000 generated songs added to the library, each answer what a count of
    the songs' fields gives, and the time per call printed (pytest -s) and held under a second"""
    import random
    s = Served(binary, card)
    try:
        rng = random.Random(7)
        words = [''.join(rng.choice('abcdefghijklmnoprstuvwy') for _ in range(rng.randint(2, 8))).capitalize() for _ in range(600)]
        name = lambda k: ' '.join(rng.choice(words) for _ in range(k))
        artists, albums = [name(2) for _ in range(500)], [name(3) for _ in range(1000)]
        made = [(100000 + i, name(rng.randint(1, 4)), rng.choice(artists), rng.choice(albums)) for i in range(10000)]
        db = sqlite3.connect(card/'mnt/data/vamp/library.db')
        db.executemany("insert into songtable(id, name, songer, album, fileurl, time, time_end) values (?, ?, ?, ?, ?, 0, 1)",
                       [(i, t, a, al, f'/mnt/mmc/Gen/{i}.flac') for i, t, a, al in made])
        db.commit()
        rows = [r for r in db.execute("select name, songer, album, fileurl from songtable") if not r[3].lower().startswith(('/mnt/mmc/podcasts/', '/mnt/mmc/audiobooks/')) and not r[3].lower().endswith('.m4b')]
        db.close()
        rows += [(n, a, al, '') for n, a, al in sqlite3.connect(card/'mnt/mmc/.vamp/catalogue.db').execute('select name, songer, album from servertable')]
        for text in ('', 'a', 'ra', 'ka '):
            want = {}
            for r in rows:
                seen = set()
                for f in r[:3]:
                    f = (f or '').lower()
                    seen |= {f[i + len(text)] for i in range(len(f) - len(text)) if f.startswith(text, i)}
                for ch in seen:
                    want[ch] = want.get(ch, 0) + 1
            times = []
            for _ in range(5):
                t0 = time.monotonic()
                got = answer(s.sock, f'search-next {urllib.parse.quote(text, safe="")}')
                times.append(time.monotonic() - t0)
            assert {c.decode(): n for c, n in offered(got)} == want, text
            print(f'search-next {text!r}: {len(got) - 1} characters, {sorted(times)[2] * 1000:.1f} ms a call (the median of 5)')
            assert sorted(times)[2] < 1.0, times
    finally:
        s.stop()


def test_q2lib_a_server_song_that_cannot_play_now_says_away(binary, card):
    """patch/catalogue.c path_unavailable, which greys a row: a server song with no offline copy while no app's server
    is up (its /tmp/q2-<app>.state server=down) or there is no link (Wi-Fi off; Smart Wi-Fi's radio off counts as
    one, to be woken); a card song and a server song with its copy never"""
    net = Net(card, state='connected')
    s = Served(binary, card)
    try:
        (card/'mnt/mmc/.subsonic/catalogue.avail').write_text('sid2\t/mnt/mmc/.subsonic/stream/Other [sid2].mp3\n')
        end = time.monotonic() + 10
        while time.monotonic() < end and not any(r[0] == SERVER_SONG + 1 and r[3] for r in meta(card)):
            time.sleep(0.2)

        def away():
            time.sleep(1.1)  # looked at once a second
            got = lines(s.sock, 'Q2LIB/1', 'songs', want=7)[1:]
            assert got[-1] == 'ok', got
            return [int(g.split()[1][3:]) for g in got[:-1] if g.endswith(' away=1')]
        assert away() == [], 'joined, the server up'
        (card/'tmp').mkdir(exist_ok=True)
        (card/'tmp/q2-subsonic.state').write_text('app=subsonic\nserver=down\n')
        assert away() == [SERVER_SONG], 'its server down: the song with no copy'
        assert lines(s.sock, 'Q2LIB/1', f'song {SERVER_SONG}', want=2)[1].endswith(' source=subsonic away=1')
        (card/'tmp/q2-subsonic.state').write_text('app=subsonic\n')
        net.state, net.smart = 'off', 0
        assert away() == [SERVER_SONG], 'Wi-Fi off'
        net.smart = 1
        assert away() == [], "Smart Wi-Fi's radio off: a press wakes it"
    finally:
        s.stop()


def test_q2lib_an_artist_or_album_none_of_whose_songs_can_play_now_says_away(binary, card):
    """patch/catalogue.c group_unavailable, which greys Search's Artists and Albums rows (catalogue_artist_unavailable,
    catalogue_album_unavailable) and the Library's album rows: while the catalogue is not online, a name (an album's,
    or an artist's as artist or album artist, case aside) that no card song has and no server song of it with an
    offline copy has; by name, as today, so a card song of the same name keeps it playable"""
    import socket
    Net(card, state='connected')
    s = Served(binary, card)
    asks = ('albums', 'artists', 'albums decade=1990', 'albums name=i', 'artists name=s')
    try:
        (card/'mnt/mmc/.subsonic/catalogue.avail').write_text('sid2\t/mnt/mmc/.subsonic/stream/Other [sid2].mp3\n')
        end = time.monotonic() + 10
        while time.monotonic() < end and not any(r[0] == SERVER_SONG + 1 and r[3] for r in meta(card)):
            time.sleep(0.2)

        def marked():
            """each ask's names said away, once a whole set of answers"""
            c = socket.socket(socket.AF_UNIX)
            c.connect(str(s.sock))
            c.settimeout(8)
            f = c.makefile('rw')
            f.write('Q2LIB/1\n' + ''.join(a + '\n' for a in asks))
            f.flush()
            assert f.readline().strip() == 'Q2LIB/1 ok'
            got = []
            for _ in asks:
                names = []
                while (line := f.readline().strip()) != 'ok':
                    assert line.startswith(('album ', 'artist ')), line
                    if line.endswith(' away=1'):
                        names.append(line.split(' ')[1][5:])
                got.append(names)
            c.close()
            return got

        def settles(want, why):
            """the answers asked again until they are want (online is looked at once a second)"""
            end = time.monotonic() + 5
            while (got := marked()) != want and time.monotonic() < end:
                time.sleep(0.2)
            assert got == want, why

        def rescan(*songs):
            """card songs added and the library scanned again, told by watch"""
            for path, tags in songs:
                song(card/'mnt/mmc/Music'/path, **tags)
            c = socket.socket(socket.AF_UNIX)
            c.connect(str(s.sock))
            c.settimeout(30)
            f = c.makefile('rw')
            f.write('Q2LIB/1\nwatch\n')
            f.flush()
            assert [f.readline().strip() for _ in range(2)] == ['Q2LIB/1 ok', 'ok']
            s.p.send_signal(signal.SIGHUP)
            while f.readline().strip() != 'changed library':
                pass
            c.close()

        settles([[]] * 5, 'joined, the server up: none')
        (card/'tmp').mkdir(exist_ok=True)
        (card/'tmp/q2-subsonic.state').write_text('app=subsonic\nserver=down\n')
        settles([['Live'], ['Sam'], ['Live'], ['Live'], ['Sam']], "its server down: Sam's Live, not Sue's B-Sides with its copy")
        rescan(('Zed/z.flac', {'title': 'Zeta', 'artist': 'Zed', 'album': 'LIVE'}))
        settles([[], ['Sam'], [], [], ['Sam']], "a card album named LIVE (undated, in no decade): every Live line plays")
        rescan(('Yan/y.flac', {'title': 'Ypsilon', 'artist': 'Yan', 'album': 'Why', 'album_artist': 'SAM'}))
        settles([[], [], [], [], []], "a card song with SAM its album artist: Sam's name plays")
    finally:
        s.stop()


# ---- Sync Offline (docs/libd.md#sync-offline) ----

import re  # noqa: E402

SAM = 1073741824  # Server<tab>Song, sid1
SUE = 1073741825  # Other, sid2


def told(w, prefix):
    """the next watch line starting with prefix (the scan's and the files' lines passed over)"""
    while not (line := w.read()).startswith(prefix):
        assert line, f'the connection closed before {prefix!r}'
    return line


def sync_word(sock, song):
    line = lines(sock, 'Q2LIB/1', f'song {song}', want=2)[1]
    assert line.startswith(f'song id={song} '), line
    return [w for w in line.split(' ') if w.startswith('sync=')]


def test_q2lib_a_server_song_s_line_says_its_sync_offline_state(served, card):
    """today's offline_row: Sync Offline (sync=0) or Stop Syncing Offline (sync=1) by the song's line in its app's
    offline.txt (patch/offline.c offline_state), none for a card song, for an app without offline=1, while the app
    syncs its Entire Library, or for a list that is a link off the card"""
    app = card/'mnt/mmc/.subsonic'
    assert sync_word(served.sock, SAM) == ['sync=0'] and sync_word(served.sock, SUE) == ['sync=0'], 'no offline.txt yet'
    assert sync_word(served.sock, 1) == [], 'a card song'
    (app/'offline.txt').write_bytes(b'artist\tSam\tSam\r\nalbum\talb2\tB-Sides\nsong\tsid1\tServer Song\r\nsong\tsid2\n')
    assert sync_word(served.sock, SAM) == ['sync=1'], 'its line, CRLF ended'
    assert sync_word(served.sock, SUE) == ['sync=0'], 'a line with one tab is no item, nor its album or artist'
    (app/'offline.txt').write_bytes(b'x' * (64 << 10) + b'\nsong\tsid2\tOther\n')
    assert sync_word(served.sock, SUE) == ['sync=0'], 'a line past the first 64 KB is not read'
    (app/'offline.txt').write_bytes(b'song\tsid2\tOther\nlibrary\tall\tEntire Library\n')
    assert sync_word(served.sock, SUE) == ['sync=1'], 'the first line that says either decides'
    assert sync_word(served.sock, SAM) == [], 'Entire Library chosen: no row'
    (app/'offline.txt').unlink()
    outside = card/'elsewhere.txt'
    outside.write_bytes(b'song\tsid1\tServer Song\n')
    (app/'offline.txt').symlink_to(outside)
    assert sync_word(served.sock, SAM) == ['sync=0'], 'a list read through a link off the card'
    (app/'q2app').write_text('name=Subsonic\ncatalogue=1\nlyrics=1\n')
    end = time.monotonic() + 5  # its q2app is read again within a second
    while time.monotonic() < end and sync_word(served.sock, SAM):
        time.sleep(0.2)
    assert sync_word(served.sock, SAM) == [], 'an app without offline=1 (an older Subsonic): no row'


class StandInApp:
    """the app's side as q2-subsonic keeps it: started by a stand-in q2pkgd (Q2PKG/1 start) when asked, then listening
    on its browse socket a second later; each request it finds it answers in its state file, offlineack=<seq> <words>, and adds the
    item to offline.txt or takes it out. answer=False: it listens and never answers"""
    def __init__(self, root, running=False, answer=True):
        self.root, self.answer, self.seen, self.starts, self.at_start = root, answer, [], [], None
        self.req = root/'tmp/q2-subsonic.offline'
        (root/'tmp').mkdir(exist_ok=True)
        self.pkg = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.pkg.bind(str(root/'run/vamp/pkg.sock'))
        self.pkg.listen(4)
        self.stop = threading.Event()
        threading.Thread(target=self.pkgd, daemon=True).start()
        if running:
            self.listen()

    def pkgd(self):
        while not self.stop.is_set():
            try:
                c, _ = self.pkg.accept()
            except OSError:
                return
            got = b''
            while got.count(b'\n') < 2 and (b := c.recv(100)):
                got += b
            self.starts.append(got.decode())
            c.sendall(b'Q2PKG/1 ok\nok\n')
            c.close()
            if not self.stop.wait(1):  # the app up a second after q2pkgd answered, as a real one takes a while
                self.listen()

    def listen(self):
        self.at_start = self.req.exists()  # an app takes a request already there as answered
        short = self.root/'b'  # bound at a short path (sun_path's 108 bytes), then named as the app names it
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(str(short))
        os.replace(short, self.root/'tmp/q2-subsonic.browse.sock')
        threading.Thread(target=self.run, daemon=True).start()

    def run(self):
        done = set()
        while not self.stop.wait(0.05):
            if not self.req.exists() or self.req.stat().st_ino in done:
                continue
            body = self.req.read_bytes()
            done.add(self.req.stat().st_ino)
            self.seen.append(body)
            if not self.answer:
                continue
            seq, op, kind, sid = body.decode().split(' ')
            lst = self.root/'mnt/mmc/.subsonic/offline.txt'
            items = [l for l in (lst.read_text().splitlines() if lst.exists() else []) if not l.startswith(f'{kind}\t{sid.strip()}\t')]
            lst.write_text(''.join(l + '\n' for l in items + ([f'{kind}\t{sid.strip()}\tServer Song'] if op == 'add' else [])))
            words = 'Syncing offline · Server Song' if op == 'add' else 'Removed from offline'
            (self.root/'tmp/q2-subsonic.state').write_text(f'reach=up\nofflineack={seq} {words}\n')

    def close(self):
        self.stop.set()
        self.pkg.close()


def test_q2lib_sync_offline_asks_the_song_s_app_as_today_s_firmware_does(served, card):
    """Sync Offline pressed (patch/addon.c addon_offline_ask): the app started first (q2pkgd), the request written
    once it listens, "<seq> add song <sid>" whole, never through a link left where it is written; the app's answer a
    watch line, and the song's line then Stop Syncing Offline; Stop Syncing Offline to the app now running, with no
    second start, a seq one on (time * 8 + n % 8)"""
    victim = card/'outside.txt'
    victim.write_text('keep')
    (card/'tmp').mkdir(exist_ok=True)
    (card/'tmp/q2-subsonic.offline.q2libd').symlink_to(victim)
    app = StandInApp(card)
    try:
        w = Watch(served.sock)
        assert w.ask(f'offline add {SAM}') == 'ok'
        assert told(w, 'offline ') == f'offline id={SAM} app=subsonic state=answered text=Syncing%20offline%20·%20Server%20Song'
        assert app.starts == ['Q2PKG/1\nstart subsonic\n'], 'the app started by q2pkgd'
        assert app.at_start is False, 'no request there before the app listened'
        assert victim.read_text() == 'keep', 'the request was written through no link'
        assert len(app.seen) == 1 and re.fullmatch(rb'(\d+) add song sid1\n', app.seen[0]), app.seen
        seq = int(app.seen[0].split(b' ')[0])
        assert abs((int(time.time()) * 8 & 0xffffffff) - seq) < 8 * 60, 'its seq: the time times 8 and a count, in 32 bits'
        assert sync_word(served.sock, SAM) == ['sync=1'], "the app's list says it now"
        assert w.ask(f'offline remove {SAM}') == 'ok'
        assert told(w, 'offline ') == f'offline id={SAM} app=subsonic state=answered text=Removed%20from%20offline'
        assert len(app.starts) == 1, 'the app listening: not started again'
        two = int(app.seen[1].split(b' ')[0])
        assert app.seen[1] == f'{two} remove song sid1\n'.encode() and two % 8 == (seq + 1) % 8 and two != seq, app.seen
        assert sync_word(served.sock, SAM) == ['sync=0']
    finally:
        app.close()


def test_q2lib_sync_offline_refuses_what_today_s_row_would_not_offer(served, card):
    got = lines(served.sock, 'Q2LIB/1', 'offline add 1', 'offline add 99', f'offline sync {SAM}', 'offline add',
                f'offline add {SAM} x', want=6)
    assert got[1:] == ['err none', 'err none', 'err argument', 'err argument', 'err argument'], got
    (card/'mnt/mmc/.subsonic/offline.txt').write_text('library\tall\tEntire Library\n')
    assert lines(served.sock, 'Q2LIB/1', f'offline add {SAM}', want=2)[1] == 'err none', 'Entire Library: no row to press'
    assert not (card/'tmp/q2-subsonic.offline').exists()


def test_q2lib_sync_offline_with_no_app_to_start_or_no_answer(served, card):
    """q2pkgd not there to start the app: unreachable at once (today's "Couldn't reach the app"); an app that listens
    and never answers: noanswer 25 s on (today's "<name> didn't answer"); a second press replaces the first"""
    w = Watch(served.sock)
    assert w.ask(f'offline add {SUE}') == 'ok'
    assert told(w, 'offline ') == f'offline id={SUE} app=subsonic state=unreachable'
    assert not (card/'tmp/q2-subsonic.offline').exists(), 'nothing written for an app not listening'
    app = StandInApp(card, running=True, answer=False)
    try:
        assert w.ask(f'offline add {SUE}') == 'ok' and w.ask(f'offline add {SAM}') == 'ok'
        start = time.monotonic()
        assert told(w, 'offline ') == f'offline id={SAM} app=subsonic state=noanswer', 'the second, which replaced the first'
        assert 24 < time.monotonic() - start < 28
        assert app.seen[-1].endswith(b' add song sid1\n'), app.seen
    finally:
        app.close()


def test_q2lib_sync_offline_needs_library_write(binary, card):
    if os.getuid() == 0:
        pytest.skip('root may use every socket')
    s = Served(binary, card, perms=[p for p in conformance.PERMISSIONS if p != 'library-write'])
    try:
        assert lines(s.sock, 'Q2LIB/1', f'offline add {SAM}', f'offline remove {SAM}', want=3)[1:] == ['err permission'] * 2
    finally:
        s.stop()
