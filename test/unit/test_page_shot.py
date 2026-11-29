"""tools/ci/page_shot.py: the walks to today's pages, the card files they need, the theme written into config.ini and
the run's lease, against a stand-in emulator (no pool, no build: the real one runs only inside q2env on the Mac)."""
import pathlib
import sys
import types

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT/'tools/ci'))
import page_shot  # noqa: E402
import smoke  # noqa: E402


class Emu:
    """The emulator a step drives: every input kept, and the window on top after each Centre from tops (the last
    one kept once they run out)."""

    def __init__(self, tops=('home_page',)):
        self.tops, self.did = list(tops), []

    def stack(self):
        return [(0, self.tops[0])]

    def do(self, *args):
        self.did.append(args)
        if args == ('key', 'centre') and len(self.tops) > 1:
            self.tops.pop(0)

    def home(self):
        self.did.append(('home',))

    def row(self, n, from_end=False):
        self.did.append(('row', n, from_end))

    def expect(self, name, why):
        if self.tops[0] != name:
            raise smoke.Failed(f'{why}: {self.tops[0]}')

    def settle(self, box=None, most_s=3.0):
        self.did.append(('settle',))

    def q2emu(self, *args):
        self.did.append(('q2emu', *args))


@pytest.fixture(autouse=True)
def no_sleep(monkeypatch):
    monkeypatch.setattr(page_shot.time, 'sleep', lambda s: None)


def test_eq_walk_goes_to_playback_then_its_first_row_and_on_to_advanced():
    e = Emu(['home_page', 'playset_page'])
    page_shot.to_eq(e)
    page_shot.eq_advanced(e)
    assert ('row', 0, True) in e.did and ('row', 3, False) in e.did and e.did[-2:] == [('wheel', -4), ('wheel', 1)]


def test_games_tries_homes_rows_until_games_opens():
    e = Emu(['home_page', 'home_page', 'now_page', 'games_page'])
    page_shot.to_games(e)
    page_shot.evening_puzzle(e)
    page_shot.evening_puzzle_menu(e)
    assert ('row', 2, False) in e.did and e.did[-2:] == [('key', 'return'), ('settle',)]


def test_card_app_tries_streamings_rows_and_returns_from_the_wrong_ones():
    e = Emu(['home_page', 'stream_page', 'stream_page', 'stream_page', 'addon_page'])
    page_shot.to_card_app(e)
    assert e.did.count(('key', 'return')) == 1 and ('row', 3, False) in e.did


def test_storage_tries_generals_rows_then_downloads_is_its_second():
    e = Emu(['home_page', 'sysset_page', 'sysset_page', 'sysset_page', 'sysset_page', 'storage_page', 'downloads_page'])
    page_shot.to_storage(e)
    assert e.did.count(('key', 'return')) == 2 and ('row', 2, False) in e.did
    page_shot.to_downloads(e)
    assert e.did[-3:] == [('row', 1, False), ('key', 'centre'), ('settle',)]


def test_storage_walk_fails_when_no_row_opens_it():
    with pytest.raises(smoke.Failed):
        page_shot.to_storage(Emu(['home_page', 'sysset_page']))


def test_storage_files_are_a_storage_app_and_its_file(tmp_path):
    page_shot.storage_files(tmp_path)
    d = tmp_path/'.storetest'
    assert 'storage=1' in (d/'q2app').read_text().split('\n')
    lines = (d/'storage.tsv').read_text().splitlines()
    assert lines[0].startswith('#Q2STORE/1\t') and all(len(x.split('\t')) == 7 for x in lines[1:]) and len(lines) == 4


def test_card_app_files_build_the_stand_in_with_the_toolchain(tmp_path, monkeypatch):
    ran = []
    monkeypatch.setitem(sys.modules, 'player', types.SimpleNamespace(toolchain=lambda: '/tc', TRIPLE='mips', ARCH=['-EL']))
    monkeypatch.setattr(page_shot.subprocess, 'run', lambda argv, check: ran.append(argv))
    page_shot.card_app_files(tmp_path)
    d = tmp_path/'.cardtest'
    assert ran[0][:2] == ['/tc/mips-gcc', '-EL'] and (d/'q2app').read_text() == 'name=Card Test\n'
    assert (d/'r/menu').read_text() == page_shot.CARD_MENU and 'q2-cardtest' in (d/'run').read_text()


@pytest.mark.parametrize('ini,light,want', [
    ('[IPOD]\nLIGHT=2\n', 1, '[IPOD]\nTHEME=3\nLIGHT=1\n'),
    ('[IPOD]\nX=1\n', 0, '[IPOD]\nTHEME=3\nLIGHT=0\nX=1\n'),
    ('[IPOD]\nTHEME=1\nLIGHT=0\n', 1, '[IPOD]\nTHEME=3\nLIGHT=1\n'),
    ('[SYSSET]\nA=1\n', 1, '[SYSSET]\nA=1\n[IPOD]\nTHEME=3\nLIGHT=1\n'),
    ('[IPOD]\nLIGHT=2\n', None, '[IPOD]\nLIGHT=2\n'),
])
def test_light_config(ini, light, want):
    assert page_shot.light_config(ini, light) == want


@pytest.mark.parametrize('asked,want', [
    (None, [n for n, _ in page_shot.PAGES]),
    (['card-app'], ['card-app']),
    (['storage'], ['storage']),
    (['downloads'], ['storage', 'downloads']),
    (['storage', 'downloads'], ['storage', 'downloads']),
    (['card-app', 'downloads'], ['card-app', 'storage', 'downloads']),
    (['eq-advanced'], ['eq-simple', 'eq-advanced']),
    (['games', 'storage'], ['eq-simple', 'eq-advanced', 'games', 'evening-puzzle', 'evening-puzzle-menu', 'card-app',
                            'storage']),
])
def test_walk_starts_at_the_last_page_from_home_before_the_first_asked(asked, want):
    assert [n for n, _ in page_shot.walk(asked)] == want


@pytest.fixture
def pool(tmp_path, monkeypatch):
    """A pool of one copy, slot 7: its config.ini, its card, the lease (prepare run on it) and the put kept."""
    copy = tmp_path/'copy'
    (copy/'state/data').mkdir(parents=True)
    (copy/'state/mmc').mkdir()
    (copy/'state/data/config.ini').write_text('[IPOD]\nLIGHT=2\n')
    build = tmp_path/'build'
    build.mkdir()
    (build/'rootfs.squashfs').write_text('')
    got = types.SimpleNamespace(put=[], copy=copy, build=build, ini_during=None, fail=None)
    monkeypatch.setattr(page_shot.emu_pool, 'copy_dir', lambda k: copy)
    monkeypatch.setattr(page_shot.emu_pool, 'put', lambda k: got.put.append(k))

    def lease(b, wait, prepare, log):
        if got.fail:
            raise got.fail
        prepare(7)
        ini = copy/'state/data/config.ini'
        got.ini_during = ini.read_text() if ini.exists() else None
        return 7
    monkeypatch.setattr(page_shot.smoke, 'lease', lease)
    return got


def test_main_shoots_the_pages_asked_and_puts_the_copy_and_its_config_back(pool, tmp_path, monkeypatch):
    emus = []

    class Fake(Emu):
        def __init__(self, slot):
            super().__init__(['home_page', 'sysset_page', 'sysset_page', 'storage_page', 'downloads_page'])
            emus.append(self)

        def boot(self):
            self.did.append(('boot',))
    monkeypatch.setattr(page_shot.smoke, 'Emulator', Fake)
    out = tmp_path/'out'
    assert page_shot.main([str(pool.build), str(out), '--light', '1', '--page', 'downloads']) == 0
    shots = [d[2] for d in emus[0].did if d[0] == 'q2emu']
    assert shots == [out/'storage.png', out/'downloads.png'] and pool.put == [7]
    assert 'LIGHT=1' in pool.ini_during and (pool.copy/'state/data/config.ini').read_text() == '[IPOD]\nLIGHT=2\n'
    assert (pool.copy/'state/mmc/.storetest/storage.tsv').exists() and not (pool.copy/'state/mmc/.cardtest').exists()


def test_main_says_why_when_the_walk_fails_and_still_puts_the_copy_back(pool, tmp_path, monkeypatch, capsys):
    class Fake(Emu):
        def __init__(self, slot):
            super().__init__(['home_page', 'sysset_page'])

        def boot(self):
            pass
    monkeypatch.setattr(page_shot.smoke, 'Emulator', Fake)
    (pool.copy/'state/data/config.ini').unlink()  # a copy with no config.ini: nothing written, nothing put back
    assert page_shot.main([str(pool.build), str(tmp_path/'out'), '--page', 'storage']) == 1
    assert 'page_shot: ' in capsys.readouterr().err and pool.put == [7]
    assert not (pool.copy/'state/data/config.ini').exists()


def test_main_with_no_emulator_free_returns_no_lease(pool, tmp_path):
    pool.fail = smoke.Unavailable('no pool emulator came free')
    assert page_shot.main([str(pool.build), str(tmp_path/'out')]) == 1 and pool.put == []


def test_main_refuses_a_folder_that_is_not_a_build(tmp_path):
    with pytest.raises(SystemExit):
        page_shot.main([str(tmp_path), str(tmp_path/'out')])


def test_games_and_card_app_walks_fail_when_no_row_opens_their_page():
    with pytest.raises(smoke.Failed):
        page_shot.to_games(Emu(['home_page']))
    with pytest.raises(smoke.Failed):
        page_shot.to_card_app(Emu(['home_page', 'stream_page']))
