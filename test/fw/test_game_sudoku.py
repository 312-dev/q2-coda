"""Sudoku (patch/game_sudoku.c) on the engine: the generator and its slices, each level's puzzles checked by an
independent solver, the wheel's cursor and the digit ring, notes, conflicts, the finish and its best, Play held for the
levels, touch, rests counted as time, saves, the glass's corners; then through Games' page."""
import ctypes as C
import math
import random

import pytest

from test_engine import (CENTER, E_CENTRE, E_NEXT, E_PLAY, E_PREV, E_TOUCH, NEXT, PLAY, PREV, RETURN, SHEET, SUDOKU, Eng,
                         GameDef, Input, api, screen)
from test_games import PAGE, Canvas, Page, fnv1a, paint, texts

GENTLE, STEADY, SHARP = range(3)
CHOOSE, MAKE, PLAYING, DONE = range(4)
G_FILL, G_PICK, G_TEST, G_FINAL, G_DONE = range(5)
TARGET = (36, 30, 24)
WORK, HOLD, RING, DISC, RR, ROW, TRIES = 7200, 45, 44, 13, 64, 36, 9
LATE = 135 * WORK
MAGIC, FILE, OLD = 0x314b4453, '/mnt/data/game-sudoku', '/mnt/data/ringnav-sudoku'
TICK, TAP, ALERT = 1, 2, 3  # clicker_kind as eng_sfx sets it
ACCENT, RED = 0x2160d8, 0xff453a
TIME_MAX = 99 * 3600 * 60


class Solver(C.Structure):
    _fields_ = [('g', C.c_ubyte * 81), ('at', C.c_ubyte * 81), ('used', C.c_ushort * 27), ('left', C.c_ushort * 81),
                *((k, C.c_int) for k in 'depth down found want n'.split())]


class Save(C.Structure):
    _fields_ = [('magic', C.c_uint), *((k, C.c_ubyte * 81) for k in 'clue sol ent'.split()),
                *((k, C.c_ubyte) for k in 'level done cur pad'.split()), ('note', C.c_ushort * 81), ('elapsed', C.c_uint),
                ('best', C.c_uint * 3), ('sum', C.c_uint)]


class Sudoku(C.Structure):
    _fields_ = [('v', Save), *((k, C.c_int) for k in 'h p x0 y0 mode sel ring pick rx ry hold last dirty record seq runs wait'.split()),
                ('key', C.c_uint * 81), ('sv', Solver), ('rng', C.c_uint),
                *((k, C.c_int) for k in 'glevel gphase gpair gclues gtries gdeep'.split()), ('gwork', C.c_uint), ('order', C.c_ubyte * 41),
                ('puz', C.c_ubyte * 81), ('gsol', C.c_ubyte * 81), ('cells', (C.c_ubyte * 9) * 27), ('of', (C.c_ubyte * 3) * 81)]


# An independent solver and grader, in Python.

def peers(i):
    r, c = divmod(i, 9)
    out = {r * 9 + k for k in range(9)} | {k * 9 + c for k in range(9)}
    out |= {(r // 3 * 3 + a) * 9 + c // 3 * 3 + b for a in range(3) for b in range(3)}
    return out - {i}


PEERS = [peers(i) for i in range(81)]
UNITS = [[r * 9 + k for k in range(9)] for r in range(9)] + [[k * 9 + c for k in range(9)] for c in range(9)] + \
        [[(b // 3 * 3 + k // 3) * 9 + b % 3 * 3 + k % 3 for k in range(9)] for b in range(9)]


def cands(g, i):
    return set(range(1, 10)) - {g[p] for p in PEERS[i]}


def count(grid, limit=2):
    """Solutions of grid, up to limit, by plain recursion (fewest candidates first)."""
    g = list(grid)
    if any(g[i] and g[i] in {g[p] for p in PEERS[i]} for i in range(81)):
        return 0
    found = [0]

    def go():
        empty = [i for i in range(81) if not g[i]]
        if not empty:
            found[0] += 1
            return
        i = min(empty, key=lambda i: len(cands(g, i)))
        for d in sorted(cands(g, i)):
            g[i] = d
            go()
            g[i] = 0
            if found[0] >= limit:
                return
    go()
    return found[0]


def singles(grid, hidden):
    """Whether naked singles (and hidden ones, with hidden) alone fill grid."""
    g = list(grid)
    while True:
        placed = False
        for i in range(81):
            if not g[i]:
                c = cands(g, i)
                if not c:
                    return False
                if len(c) == 1:
                    g[i] = c.pop()
                    placed = True
        if hidden:
            for u in UNITS:
                for d in range(1, 10):
                    if d in [g[i] for i in u]:
                        continue
                    where = [i for i in u if not g[i] and d in cands(g, i)]
                    if len(where) == 1:
                        g[where[0]] = d
                        placed = True
        if all(g):
            return True
        if not placed:
            return False


def whole(grid):
    return all(sorted(grid[i] for i in u) == list(range(1, 10)) for u in UNITS)


class Game:
    """Sudoku open on the engine over Page's clock, timers and card, at sheet height h; the sounds it made and the
    rects each frame marked are kept."""
    def __init__(self, fw, h=290, files=None):
        self.fw, self.e, self.page = fw, api(fw), Page(fw, files)
        self.rects, self.sounds = [], []
        fw.mock('widget_invalidate_force', lambda w, r, *_: self.rects.append(tuple((C.c_int * 4).from_address(r))))
        fw.mock('buzzeer_switch', lambda *_: self.sounds.append(fw.var('clicker_kind', C.c_int).value))
        self.done = C.CFUNCTYPE(None)(lambda: None)
        self.game = fw.var('eng_sudoku', GameDef)
        assert self.e['eng_open'](self.game, PAGE, SHEET, h, self.done, self.done) == 1
        self.s = Sudoku.from_address(fw.var('engine__en', C.c_void_p).value + C.sizeof(Eng) + (-C.sizeof(Eng)) % 8)
        self.fn = {k: fw.fn(f'game_sudoku__{k}', *v) for k, v in {
            'gen_run': (C.c_int, C.c_void_p, C.c_int),
            'seen': (C.c_uint, C.c_void_p, C.c_int, C.c_int), 'sane': (C.c_int, C.c_void_p),
            'clock': (C.c_void_p, C.c_char_p, C.c_uint), 'step': (C.c_int, C.c_void_p, C.POINTER(Input))}.items()}
        self.frame()

    def step(self, ticks=0, fast=None, held=0, pressed=0, released=0, tx=0, ty=0, rested=0):
        fast = ticks if fast is None else fast
        return self.fn['step'](C.addressof(self.s), C.byref(Input(0, ticks, fast, held, pressed, released, tx, ty, rested)))

    def press(self, bit, **kw):
        self.step(held=bit, pressed=bit, **kw)
        return self.step(released=bit, **({'tx': kw['tx'], 'ty': kw['ty']} if 'tx' in kw else {}))

    def frame(self, ms=16):
        """A pass of the frame timer: the rects it marked."""
        self.rects.clear()
        self.page.now += ms
        if self.e['eng_live']():
            self.e['frame'](None)
        return list(self.rects)

    def key(self, key):
        self.e['eng_key'](key, 1), self.e['eng_key'](key, 0)

    def make(self, level, seed, budget=10**9):
        """A puzzle of level from seed, budget a slice: the slices it took."""
        self.s.glevel, self.s.gtries, self.s.gwork, self.s.rng = level, 0, 0, seed
        self.fw.fn('game_sudoku__gen_fill', None, C.c_void_p)(C.addressof(self.s))
        slices = 0
        while self.s.gphase != G_DONE:
            self.fn['gen_run'](C.addressof(self.s), budget)
            slices += 1
            assert slices < 10**6
        return slices

    def puzzle(self, clue, sol, ent=None, cur=40, level=GENTLE):
        """A puzzle on the board, as a finished generator leaves it."""
        v = self.s.v
        v.clue[:], v.sol[:], v.ent[:], v.note[:] = clue, sol, ent or [0] * 81, [0] * 81
        v.level, v.done, v.cur, v.elapsed = level, 0, cur, 0
        self.s.mode, self.s.ring, self.s.hold = PLAYING, 0, 0
        self.step()

    def close(self):
        self.e['eng_close']()


SOLVED = [(r * 3 + r // 3 + c) % 9 + 1 for r in range(9) for c in range(9)]  # a shifted Latin square: a whole grid


def ink(rgb):
    """rgb as stock's canvas takes a colour (rgba: red in the low byte)."""
    return (rgb & 255) << 16 | rgb & 0xff00 | rgb >> 16


def half(sol, gaps):
    return [0 if i in gaps else d for i, d in enumerate(sol)]


@pytest.fixture
def made(fw):
    """A Gentle puzzle the generator made, on the board."""
    g = Game(fw)
    g.make(GENTLE, 0x1234567)
    g.puzzle(list(g.s.puz), list(g.s.gsol))
    yield g
    g.close()


def test_a_fresh_game_opens_on_the_levels_and_rests(fw):
    g = Game(fw)
    s = g.s
    assert g.game.name == b'Sudoku' and g.game.flags == 2 and g.game.size == C.sizeof(Sudoku) <= 2048  # ENG_STILL; the brief's 2 KB
    assert C.sizeof(Save) == 436 and (s.mode, s.sel, s.h, s.p) == (CHOOSE, GENTLE, 290, 30)
    assert not g.e['eng_live']()  # the first frame painted; nothing moves: no timer
    assert fw.var('wheel_raw', C.c_int).value == 0  # ticks
    g.close()


@pytest.mark.parametrize('h, p', [(262, 28), (276, 29), (290, 30)])
def test_the_board_is_laid_out_from_the_sheets_height(fw, h, p):
    g = Game(fw, h=h)
    assert (g.s.p, g.s.x0, g.s.y0) == (p, (375 - 9 * p - 1) // 2, (h - 9 * p - 1) // 2)
    g.close()


@pytest.mark.parametrize('level', [GENTLE, STEADY, SHARP])
def test_200_puzzles_a_level_each_have_one_solution_and_need_their_levels_technique(fw, level):
    """An independent solver counts each puzzle's solutions, and singles alone grade it: Gentle by naked singles,
    Steady needing hidden ones too, Sharp needing more than singles (unless the generator ran out of fresh grids, a
    rare case counted here, as is one that ran past the work after which no fresh grid is tried). Each is symmetric, its clues its solution's, and made within 3 s of 150-step slices."""
    g = Game(fw)
    rnd, slices, kept, clues = random.Random(level), [], 0, []
    for k in range(200):
        n = g.make(level, rnd.getrandbits(32) | 1, WORK)
        clue, sol = list(g.s.puz), list(g.s.gsol)
        assert whole(sol) and all(c in (0, d) for c, d in zip(clue, sol))
        assert all(bool(clue[i]) == bool(clue[80 - i]) for i in range(81)), k  # removed in symmetric pairs
        assert count(clue) == 1, k
        n_clues = sum(map(bool, clue))
        assert n_clues >= TARGET[level] - 1  # a pair at a time: one under where the centre went last
        if level == GENTLE:
            assert singles(clue, False)
        elif level == STEADY:
            assert singles(clue, True) and (not singles(clue, False) or g.s.gtries == TRIES or g.s.gwork >= LATE)
            kept += singles(clue, False)
        else:
            assert not singles(clue, True) or g.s.gtries == TRIES or g.s.gwork >= LATE
            kept += singles(clue, True)
        slices.append(n)
        clues.append(n_clues)
    assert max(slices) <= 180, max(slices)  # 3 s of steps
    assert kept <= 8  # kept at a limit, though singles solve it: 4 % at most (7 of these 200 measured, Sharp)
    g.close()


@pytest.mark.parametrize('level', [GENTLE, STEADY, SHARP])
def test_a_sliced_generator_makes_the_same_puzzle_as_one_unsliced(fw, level):
    g = Game(fw)
    for seed in (1, 77, 0xdeadbeef):
        g.make(level, seed)
        whole_run = (bytes(g.s.puz), bytes(g.s.gsol))
        for budget in (WORK, 997, 1):
            g.make(level, seed, budget)
            assert (bytes(g.s.puz), bytes(g.s.gsol)) == whole_run, (seed, budget)
    g.close()


def test_a_slice_overruns_its_work_by_one_piece_at_most(fw):
    """gen_run stops once its work is spent; the last piece (a cell scan, one pass of singles) may take it under 0,
    by a pass of singles at most: 160 for its cells and 20 a unit for its hidden singles."""
    g = Game(fw)
    worst = 0
    for level in (GENTLE, STEADY, SHARP):
        g.s.glevel, g.s.gtries, g.s.gwork, g.s.rng = level, 0, 0, 99
        fw.fn('game_sudoku__gen_fill', None, C.c_void_p)(C.addressof(g.s))
        while g.s.gphase != G_DONE:
            left = g.fn['gen_run'](C.addressof(g.s), WORK)
            if g.s.gphase != G_DONE:
                assert -(160 + 27 * 20) <= left <= 0
                worst = min(worst, left)
    assert worst < -50  # it does overrun, a little
    g.close()


def test_centre_on_a_level_makes_a_puzzle_over_steps_with_a_progress_rule_then_plays_it(fw):
    g = Game(fw)
    s = g.s
    g.key(NEXT)
    rects = g.frame()
    assert s.sel == STEADY and rects == [(0, s.h // 2 - 66 + 24, 375, 108)]
    g.key(NEXT), g.key(NEXT)
    g.frame()
    assert s.sel == SHARP  # held at the last
    g.key(CENTER)
    g.frame()
    assert s.mode == MAKE and g.e['eng_live']()
    rule = (40, s.h // 2 - 66 + 24 + 108 + 8, 295, 2)
    frames, canvas, shown = 0, Canvas(fw), False
    while s.mode == MAKE:
        rects = g.frame()
        frames += 1
        assert rects in ([rule], [(0, 0, 375, s.h)]) and frames <= 180
        if s.mode == MAKE and s.gphase == G_TEST and s.gpair > 10 and not shown:  # the rule: the pairs tried, of 41
            buf = screen(canvas)
            g.e['eng_paint'](canvas.p)
            done = 40 + 295 * s.gpair // 41
            at = lambda x: buf[(30 + rule[1]) * 375 + x] & 0xffffff
            assert at(40) == at(done - 1) == ACCENT and at(done + 1) == at(334) == 0x333333 and 'making a puzzle' in said(canvas.ops)
            shown = True
    assert shown
    assert s.mode == PLAYING and s.v.level == SHARP and s.v.cur == 40 and s.v.elapsed <= 1
    assert bytes(s.v.clue) == bytes(s.puz) and bytes(s.v.sol) == bytes(s.gsol) and not any(s.v.ent)
    g.frame()
    assert not g.e['eng_live']()  # at rest on the board
    g.close()


def test_the_wheel_walks_the_cells_in_reading_order_fast_for_long_travel_and_prev_next_jump_a_box(made):
    g, v = made, made.s.v
    g.step(ticks=1)
    assert v.cur == 41
    g.step(ticks=2, fast=30)
    assert v.cur == 71  # fast: the wheel's speed
    g.step(ticks=1, fast=15)
    assert v.cur == 5  # wraps
    g.step(ticks=-1, fast=-6)
    assert v.cur == 80
    v.cur = 4  # box 1, its middle top
    g.press(E_NEXT)
    assert v.cur == 7
    g.press(E_NEXT)
    assert v.cur == 28  # box 3, the next band
    g.press(E_PREV), g.press(E_PREV), g.press(E_PREV)
    assert v.cur == 1  # back through boxes 2 and 1 to 0, its place kept


def legal(g, i):
    clues = {g.s.v.clue[p] for p in PEERS[i]} - {0}
    return [d for d in range(1, 10) if d not in clues]


def test_the_ring_offers_exactly_the_digits_the_cells_clues_leave(made):
    g, s = made, made.s
    rnd = random.Random(5)
    blanks = [i for i in range(81) if not s.v.clue[i]]
    for i in rnd.sample(blanks, 25):
        s.v.cur = i
        g.press(E_CENTRE)
        assert s.ring
        seen = [s.pick]
        for _ in range(12):
            g.step(ticks=1)
            seen.append(s.pick)
        assert sorted(set(seen)) == legal(g, i)
        back = [s.pick]
        for _ in range(len(legal(g, i))):
            g.step(ticks=-1)
            back.append(s.pick)
        assert back[-1] == back[0] and sorted(set(back)) == legal(g, i)
        clued = g.fn['seen'](C.addressof(s), i, 1)
        assert [d for d in range(1, 10) if not clued >> (d - 1) & 1] == legal(g, i)
        g.step(ticks=3)
        assert s.pick in legal(g, i)
        g.press(E_CENTRE)
        assert not s.ring and s.v.ent[i] == s.pick
    clue = next(i for i in range(81) if s.v.clue[i])
    s.v.cur = clue
    g.press(E_CENTRE)
    assert not s.ring  # a clue takes no digit


def test_centre_places_the_digit_with_a_tap_and_the_ring_opens_at_the_cells_entry_or_the_last_digit(made):
    g, s = made, made.s
    i, j = [k for k in range(81) if not s.v.clue[k]][:2]
    s.v.cur = i
    g.sounds.clear()
    g.press(E_CENTRE)
    first = s.pick
    assert first == legal(g, i)[0]
    g.step(ticks=1)
    want = s.pick
    g.press(E_CENTRE)
    assert s.v.ent[i] == want and s.last == want and not s.ring and g.sounds[-1] in (TAP, ALERT)
    g.press(E_CENTRE)
    assert s.pick == want  # its entry
    g.press(E_CENTRE)
    assert s.v.ent[i] == want  # the same digit: no change
    s.v.cur = j
    g.press(E_CENTRE)
    assert s.pick == (want if want in legal(g, j) else legal(g, j)[0])


def test_play_toggles_a_note_with_the_ring_open_and_notes_show_as_dots(made):
    g, s = made, made.s
    i = next(k for k in range(81) if not s.v.clue[k])
    s.v.cur = i
    g.press(E_CENTRE)
    a = s.pick
    g.press(E_PLAY)
    g.step(ticks=1)
    b = s.pick
    g.press(E_PLAY)
    assert s.v.note[i] == (1 << (a - 1)) | (1 << (b - 1)) and s.ring and not s.v.ent[i]
    g.press(E_PLAY)
    assert s.v.note[i] == 1 << (a - 1)
    g.press(E_NEXT)
    assert not s.ring and not s.v.ent[i] and s.v.cur == i  # Previous or Next shuts the ring, nothing placed
    g.press(E_CENTRE)
    assert s.key[i] >> 8 == s.v.note[i] and s.key[i] >> 4 & 15 == 0  # its look: the notes, no digit
    canvas = Canvas(g.fw)
    s.ring = 0
    buf = screen(canvas)
    g.e['eng_paint'](canvas.p)
    x, y = s.x0 + i % 9 * s.p + 1, s.y0 + i // 9 * s.p + 1
    k, q = a - 1, (s.p - 1) // 3
    dx, dy = x + k % 3 * q + q // 2, y + k // 3 * q + q // 2
    assert buf[(30 + dy) * 375 + dx] == buf[(30 + dy + 1) * 375 + dx + 1] == 0xffffffff  # 2 px, white on the cursor
    lit = [(xx, yy) for yy in range(y, y + s.p - 1) for xx in range(x, x + s.p - 1) if buf[(30 + yy) * 375 + xx] != 0xff000000 | ACCENT]
    assert len(lit) == 4  # one dot, nothing else in the cell
    s.v.cur = (i + 1) % 81
    g.step()
    buf = screen(canvas)
    g.e['eng_paint'](canvas.p)
    assert buf[(30 + dy) * 375 + dx] == 0xff858585  # off the cursor: Text Tertiary


def test_play_with_the_ring_shut_clears_the_entry_then_the_notes_and_held_opens_the_levels(made):
    g, s = made, made.s
    i = next(k for k in range(81) if not s.v.clue[k])
    s.v.cur, s.v.ent[i], s.v.note[i] = i, 4, 0b101
    g.press(E_PLAY)
    assert s.v.ent[i] == 0 and s.v.note[i] == 0b101 and s.mode == PLAYING
    g.press(E_PLAY)
    assert s.v.note[i] == 0
    puzzle = bytes(s.v)
    assert g.step(held=E_PLAY, pressed=E_PLAY) == 1  # held: the timer keeps going
    for _ in range(HOLD - 3):
        assert g.step(held=E_PLAY) == 1 and s.mode == PLAYING
    g.step(held=E_PLAY)
    assert s.mode == CHOOSE and s.hold == 0
    g.step(released=E_PLAY)
    assert s.mode == CHOOSE and bytes(s.v)[:-20] == puzzle[:-20]  # the puzzle kept (but its time)
    canvas = Canvas(g.fw)
    buf = screen(canvas)  # kept: draw writes into it
    g.e['eng_paint'](canvas.p)
    assert 'play: back to the puzzle' in said(canvas.ops)
    g.press(E_PLAY)
    assert s.mode == PLAYING
    s.v.cur = next(k for k in range(81) if s.v.clue[k])
    clue = s.v.clue[s.v.cur]
    g.press(E_PLAY)
    assert s.v.clue[s.v.cur] == clue  # a clue stays


def test_conflicts_by_row_column_and_box_show_the_entries_red(fw):
    g = Game(fw)
    gaps = {0, 1, 2, 9, 10, 11, 18, 19, 20, 27, 36, 45, 54, 60}
    g.puzzle(half(SOLVED, gaps), SOLVED, cur=80)
    s = g.s
    canvas = Canvas(fw)

    def red_cells():
        g.step()
        return {i for i in range(81) if s.key[i] >> 2 & 3 == 3}
    s.v.ent[0], s.v.ent[2] = 2, 2  # a row (no clue of cell 0's is a 2)
    assert red_cells() == {0, 2}
    s.v.ent[2], s.v.ent[27] = 0, 2  # a column
    assert red_cells() == {0, 27}
    s.v.ent[27], s.v.ent[19] = 0, 2  # a box
    assert red_cells() == {0, 19}
    s.v.ent[19] = 0
    assert red_cells() == set()
    s.v.ent[0] = 9
    assert red_cells() == {0} and s.key[8] >> 2 & 3 == 1  # against a clue: the entry red, the clue stays grey
    s.v.ent[0], s.v.ent[1] = 7, 7
    g.step()
    canvas.ops.clear()
    buf = screen(canvas)  # kept: draw writes into it
    g.e['eng_paint'](canvas.p)
    reds = [o for o in canvas.ops if o.kind == 'text' and o.color & 0xffffff == ink(RED)]
    assert sorted(o.text for o in reds) == ['7', '7']
    g.sounds.clear()
    s.v.ent[0], s.v.ent[1], s.v.cur = 2, 0, 1
    g.press(E_CENTRE)
    assert legal(g, 1) == [2] and s.pick == 2  # 2 is cell 1's alone by its clues, and cell 0 holds one
    g.press(E_CENTRE)
    assert g.sounds == [ALERT] and s.v.ent[1] == 2  # placing a clash beeps
    g.close()


def test_the_board_is_drawn_in_its_colours(fw):
    g = Game(fw)
    g.puzzle(half(SOLVED, {0, 1, 40, 41}), SOLVED, cur=40)
    s = g.s
    s.v.ent[41] = SOLVED[41]
    g.step()
    canvas = Canvas(fw)
    buf = screen(canvas)
    g.e['eng_paint'](canvas.p)
    px = lambda x, y: buf[(30 + y) * 375 + x] & 0xffffff
    cell = lambda i: (s.x0 + i % 9 * s.p + 1, s.y0 + i // 9 * s.p + 1)
    assert px(*cell(40)) == ACCENT  # the cursor's cell
    assert px(*cell(41)) == 0 and px(s.x0 + 1, s.y0) == 0x858585 and px(s.x0 + s.p, s.y0 + 5) == 0x222222  # rules
    assert px(s.x0 + 3 * s.p, s.y0 + 5) == 0x858585 and px(s.x0 - 1, s.y0 + 5) == 0 and px(5, 100) == 0
    ink = {(o.rect[0] + o.rect[2] // 2, o.rect[1]): (o.text, o.color & 0xffffff) for o in canvas.ops if o.kind == 'text'}
    clues = [t for t in ink.values() if t[1] == 0xababab]
    assert len(clues) == 77 and ('%d' % SOLVED[41], 0xffffff) in ink.values()  # clues Text Secondary, an entry Primary
    s.v.cur = 2  # a clue: every cell holding its digit gets a #333333 box
    g.step()
    buf = screen(canvas)
    canvas.ops.clear()
    g.e['eng_paint'](canvas.p)
    like = [i for i in range(81) if i != 2 and (s.v.clue[i] or s.v.ent[i]) == SOLVED[2]]
    assert like and all(px(*cell(i)) == 0x333333 for i in like)
    assert all(px(*cell(i)) == 0 for i in range(81) if i != 2 and i not in like)
    texts_on_cursor = [o for o in canvas.ops if o.kind == 'text' and o.rect[1] == cell(2)[1] and abs(o.rect[0] + o.rect[2] // 2 - cell(2)[0] - s.p // 2) < 3]
    assert texts_on_cursor and texts_on_cursor[0].color & 0xffffff == 0xffffff  # white type on the cursor
    g.close()


def test_a_cursor_move_repaints_only_the_rows_it_changed(fw):
    g = Game(fw)
    g.puzzle(half(SOLVED, set(range(0, 81, 2))), SOLVED, cur=0)
    s = g.s
    g.frame()
    g.key(NEXT)
    rects = g.frame()
    assert rects  # cell 0 and 1, and the cells sharing 1's digit (the old one held none)
    assert any(y == s.y0 for _, y, _, _ in rects) and len(rects) <= 8  # row 0's, and the rows of 1's like
    for x, y, w, h in rects:
        assert s.x0 <= x and x + w <= s.x0 + 9 * s.p + 1
    g.key(NEXT)  # to a blank: 1's like lose their boxes
    assert g.frame()
    g.frame()
    assert g.frame() == []  # at rest, nothing
    s.v.cur = 41  # more than three rows hold the old digit or the new: one rect, their span
    g.step()
    g.page.now += 16
    g.e['frame'](None)
    g.key(PREV)
    rects = g.frame()
    assert len(rects) == 1 and rects[0][3] >= 4 * s.p + 1, rects
    s.v.ent[:] = [0] * 81
    s.v.clue[:] = half(SOLVED, set(range(81)) - {0, 1, 2, 9})
    s.v.cur = 0
    g.step()
    g.page.now += 16
    g.e['frame'](None)
    g.key(NEXT)  # 1 to 2, each once on the board: row 0 alone changes, a rect of its own
    rects = g.frame()
    assert rects == [(s.x0, s.y0, 2 * s.p + 1, s.p + 1)], rects
    g.close()


def test_the_ring_turning_repaints_two_discs_and_opening_and_closing_its_disc(made):
    g, s = made, made.s
    s.v.cur = next(k for k in range(81) if not s.v.clue[k] and len(legal(g, k)) >= 2)
    g.step()
    g.page.now += 16
    g.e['frame'](None)  # the cursor's move painted
    g.key(CENTER)
    rects = g.frame()
    disc = (s.rx - RR - 1, s.ry - RR - 1, 2 * RR + 3, 2 * RR + 3)
    assert disc in rects
    g.key(NEXT)
    rects = g.frame()
    assert len(rects) == 2 and all(r[2:] == (2 * DISC + 3,) * 2 for r in rects)
    g.key(CENTER)
    rects = g.frame()
    assert disc in rects


@pytest.mark.parametrize('h', [262, 276, 290])
def test_the_ring_stays_on_the_sheet_and_inside_the_glass_for_every_cell(fw, h):
    g = Game(fw, h=h)
    g.puzzle([0] * 81, SOLVED)
    s = g.s
    for i in range(81):
        s.v.cur = i
        g.press(E_CENTRE)
        assert s.ring
        assert RR + 1 <= s.ry <= h - RR - 1 and 80 <= s.rx <= 295
        py = s.ry + 320 - h
        assert 80 <= py <= 240  # the panel's middle rows: the glass's corners are clear of the whole disc
        g.press(E_CENTRE)
    g.close()


def lit_outside_glass(buf, h):
    out = []
    for y in range(320 - h, 320):
        for x in (*range(0, 80), *range(295, 375)):
            if buf[y * 375 + x] & 0xffffff:
                ox, oy = (80 - x - .5 if x < 80 else x + .5 - 295), (80 - y - .5 if y < 80 else y + .5 - 240)
                if ox > 0 and oy > 0 and math.hypot(ox, oy) > 80:
                    out.append((x, y - (320 - h)))
    return out


@pytest.mark.parametrize('h', [262, 276, 290])
def test_nothing_lit_falls_under_the_glass_in_any_screen(fw, h):
    g = Game(fw, h=h)
    s = g.s
    canvas = Canvas(fw)

    def check():
        buf = screen(canvas, origin=(0, 320 - h))
        canvas.ops.clear()
        g.e['eng_paint'](canvas.p)
        assert lit_outside_glass(buf, h) == []
        for o in canvas.ops:
            if o.kind == 'text':
                x, y, w, hh = o.rect
                inset = g.e['eng_inset'](y + hh // 2)
                assert inset <= x and x + w <= 375 - inset, o
    s.v.best[:] = [3600 * 60 * 12, 61 * 60, 5]
    check()  # the levels
    g.puzzle([0] * 81, SOLVED)
    s.v.note[:] = [0x1ff] * 81
    for i in (0, 8, 72, 80):
        s.v.cur = i
        g.step()
        check()
        g.press(E_CENTRE)
        check()  # the ring open at a corner cell
        g.press(E_CENTRE)
    g.puzzle(SOLVED[:80] + [0], SOLVED, cur=80)
    g.press(E_CENTRE)
    while s.pick != SOLVED[80]:
        g.step(ticks=1)
    g.press(E_CENTRE)
    assert s.mode == DONE
    check()
    g.close()


def test_finishing_shows_the_time_and_the_levels_best_and_saves_them(fw):
    g = Game(fw)
    s = g.s
    g.puzzle(SOLVED[:80] + [0], SOLVED, cur=80, level=STEADY)
    s.v.elapsed = 60 * 125  # 2:05
    g.sounds.clear()
    g.press(E_CENTRE)
    while s.pick != SOLVED[80]:
        g.step(ticks=1)
    g.press(E_CENTRE)
    assert s.mode == DONE and s.v.done and s.record and s.v.best[STEADY] == s.v.elapsed < 60 * 126 and g.sounds == [TAP]
    raw = g.page.card.files[FILE]
    assert len(raw) == 436 and raw[:4] == b'SDK1' and int.from_bytes(raw[-4:], 'little') == fnv1a(raw[:-4])
    canvas = Canvas(fw)
    buf = screen(canvas)  # kept: draw writes into it
    g.e['eng_paint'](canvas.p)
    assert said(canvas.ops) == ['2:05', 'new best', 'steady', 'centre: new puzzle']
    for _ in range(12):
        g.step()
    assert g.sounds == [TAP, TAP, TAP]  # three taps, six steps apart
    assert g.step() == 0  # then nothing moves
    g.press(E_CENTRE)
    assert s.mode == CHOOSE and s.sel == STEADY
    g.puzzle(SOLVED[:80] + [0], SOLVED, cur=80, level=STEADY)
    s.v.elapsed = 60 * 200
    s.pick = SOLVED[80]
    s.ring = 1
    g.press(E_CENTRE)
    assert s.mode == DONE and not s.record and s.v.best[STEADY] < 60 * 126
    canvas.ops.clear()
    buf = screen(canvas)  # kept: draw writes into it
    g.e['eng_paint'](canvas.p)
    assert said(canvas.ops)[:2] == ['3:20', 'best 2:05']
    g.close()


@pytest.mark.parametrize('steps, text', [(0, '0:00'), (59, '0:00'), (60, '0:01'), (60 * 599, '9:59'), (60 * 600, '10:00'),
                                         (60 * 3599, '59:59'), (60 * 3600, '60:00'), (60 * 36061, '601:01'),
                                         (TIME_MAX, '5940:00')])
def test_a_time_reads_as_minutes_and_seconds(fw, steps, text):
    g = Game(fw)
    out = C.create_string_buffer(24)
    g.fn['clock'](out, steps)
    assert out.value.decode() == text
    g.close()


def test_time_counts_each_step_and_the_rests_between_and_stops_at_99_hours(made):
    g, s = made, made.s
    s.v.elapsed = 0
    g.step()
    g.step(rested=600)
    assert s.v.elapsed == 602
    s.v.elapsed = TIME_MAX - 1
    g.step(rested=100)
    assert s.v.elapsed == TIME_MAX
    s.mode = CHOOSE
    g.step(rested=100)
    assert s.v.elapsed == TIME_MAX
    s.v.elapsed, s.mode = 0, PLAYING
    g.frame()  # through the engine: ten seconds at rest, then a key
    g.page.now += 10_000
    g.key(NEXT)
    g.frame()
    assert 600 <= s.v.elapsed <= 602


def test_touch_moves_the_cursor_opens_the_ring_places_a_digit_and_a_tap_outside_shuts_it(made):
    g, s = made, made.s
    i = next(k for k in range(81) if not s.v.clue[k])
    x, y = s.x0 + i % 9 * s.p + s.p // 2, s.y0 + i // 9 * s.p + s.p // 2
    g.press(E_TOUCH, tx=x, ty=y)
    assert s.v.cur == i and s.ring
    d = legal(g, i)[-1]
    a = (d - 1) * 1024 // 9
    dx = s.rx + round(math.sin(a * math.tau / 1024) * RING)
    dy = s.ry - round(math.cos(a * math.tau / 1024) * RING)
    bad = [k for k in range(1, 10) if k not in legal(g, i)]
    if bad:
        b = (bad[0] - 1) * 1024 // 9
        g.press(E_TOUCH, tx=s.rx + round(math.sin(b * math.tau / 1024) * RING), ty=s.ry - round(math.cos(b * math.tau / 1024) * RING))
        assert s.ring and not s.v.ent[i]  # an impossible digit takes no tap
    g.press(E_TOUCH, tx=s.rx, ty=s.ry)
    assert s.ring  # the ring's middle: nothing
    g.press(E_TOUCH, tx=dx, ty=dy)
    assert not s.ring and s.v.ent[i] == d
    g.press(E_TOUCH, tx=x, ty=y)
    assert s.ring
    g.press(E_TOUCH, tx=5 if s.rx > 150 else 370, ty=5)
    assert not s.ring and s.v.ent[i] == d
    clue = next(k for k in range(81) if s.v.clue[k])
    g.press(E_TOUCH, tx=s.x0 + clue % 9 * s.p + 3, ty=s.y0 + clue // 9 * s.p + 3)
    assert s.v.cur == clue and not s.ring
    g.press(E_TOUCH, tx=2, ty=2)
    assert s.v.cur == clue  # off the board: nothing
    s.mode = CHOOSE
    y0 = s.h // 2 - 66
    g.press(E_TOUCH, tx=100, ty=y0 + 2)
    assert s.mode == CHOOSE  # the heading is no level
    g.press(E_TOUCH, tx=100, ty=y0 + 24 + ROW * 2 + 5)
    assert s.mode == MAKE and s.sel == SHARP and s.glevel == SHARP


def said(ops):
    """The words drawn, lower case: this build's theme may write capitals."""
    return [t.lower() for t in texts(ops)]


def blob(v):
    raw = bytearray(bytes(v))
    raw[:4] = MAGIC.to_bytes(4, 'little')
    raw[-4:] = fnv1a(bytes(raw[:-4])).to_bytes(4, 'little')
    return bytes(raw)


def a_save(**kw):
    v = Save()
    v.clue[:] = half(SOLVED, set(range(0, 81, 3)))
    v.sol[:] = SOLVED
    v.ent[3], v.note[6], v.cur, v.level, v.elapsed = SOLVED[3], 0b11, 6, SHARP, 4321
    v.best[:] = [100, 0, 7000]
    for k, val in kw.items():
        if '.' in k:
            name, at = k.split('.')
            getattr(v, name)[int(at)] = val
        else:
            setattr(v, k, val)
    return v


def test_a_save_comes_back_with_its_entries_notes_cursor_time_and_bests(fw):
    g = Game(fw, files={FILE: blob(a_save())})
    s = g.s
    assert s.mode == PLAYING and s.v.cur == 6 and s.v.ent[3] == SOLVED[3] and s.v.note[6] == 0b11
    assert s.v.elapsed == 4321 + 1  # and the first frame's step
    assert list(s.v.best) == [100, 0, 7000] and s.v.level == SHARP
    s.v.note[9] = 0b100000001
    g.e['eng_hold']()  # a pause: written
    g.close()
    again = Game(fw, files=dict(g.page.card.files))
    assert again.s.v.note[9] == 0b100000001 and again.s.v.note[6] == 0b11 and again.s.mode == PLAYING
    again.close()


def test_a_finished_save_opens_on_the_levels(fw):
    g = Game(fw, files={FILE: blob(a_save(done=1))})
    assert g.s.mode == CHOOSE and g.s.sel == SHARP and list(g.s.v.best) == [100, 0, 7000]
    g.close()


@pytest.mark.parametrize('change', [
    dict(level=3), dict(done=2), dict(cur=81), dict(elapsed=TIME_MAX + 1), {'best.1': TIME_MAX + 1},
    {'sol.0': SOLVED[1]},  # no longer a whole grid
    {'clue.0': SOLVED[0] % 9 + 1},  # a clue against its solution
    {'ent.1': 2},  # an entry on a clue
    {'ent.0': 10}, {'note.2': 0x200},
])
def test_a_sealed_save_that_no_game_made_reads_as_none(fw, change):
    g = Game(fw, files={FILE: blob(a_save(**change))})
    assert g.s.mode == CHOOSE and not any(bytes(g.s.v)[4:-4]) and not g.fn['sane'](C.addressof(g.s))
    g.close()


@pytest.mark.parametrize('kind', ['torn', 'short', 'foreign'])
def test_a_torn_short_or_foreign_save_reads_as_none(fw, kind):
    raw = blob(a_save())
    raw = {'torn': raw[:100] + bytes([raw[100] ^ 1]) + raw[101:], 'short': raw[:300],
           'foreign': (0x314b5242).to_bytes(4, 'little') + raw[4:-4] + fnv1a((0x314b5242).to_bytes(4, 'little') + raw[4:-4]).to_bytes(4, 'little')}[kind]
    g = Game(fw, files={FILE: raw})
    assert g.s.mode == CHOOSE and not any(g.s.v.best)
    g.close()


def test_a_pause_saves_only_what_changed_and_never_an_empty_board(fw):
    g = Game(fw)
    g.e['eng_hold'](), g.e['eng_run']()
    assert FILE not in g.page.card.files  # nothing to keep
    g.close()
    g = Game(fw, files={FILE: blob(a_save())})
    del g.page.card.files[FILE]
    g.e['eng_hold']()
    assert FILE in g.page.card.files  # the first frame's step of play: its time
    del g.page.card.files[FILE]
    g.e['eng_run'](), g.e['eng_hold']()
    assert FILE not in g.page.card.files
    g.page.card.fail = True
    fw.mock('navigator_to_with_context', lambda *_: 0)  # the toast
    g.e['eng_run']()
    g.step()
    g.e['eng_hold']()
    assert g.s.dirty == 1  # failed: tried again at the next pause
    g.page.card.fail = False
    g.e['eng_run'](), g.e['eng_hold']()
    assert FILE in g.page.card.files and g.s.dirty == 0
    g.close()


def test_the_old_games_sudoku_save_is_left_untouched(fw):
    old = bytes(range(92))
    p = Page(fw, {OLD: old})
    p.go(SUDOKU)
    s = Sudoku.from_address(fw.var('engine__en', C.c_void_p).value + C.sizeof(Eng) + (-C.sizeof(Eng)) % 8)
    assert s.mode == CHOOSE
    p.key(RETURN), p.key(RETURN)  # its menu, Continue
    p.go(0)
    p.close()
    assert p.card.files[OLD] == old and {f for f in p.card.files if 'sudoku' in f} == {OLD}


def test_sudoku_is_the_engines_second_row_and_pauses_under_games_menu(fw):
    p = Page(fw)
    assert p.s.engines == 2 and p.s.rows == 5
    p.go(SUDOKU)
    assert p.s.screen == SUDOKU
    canvas = Canvas(fw)
    buf = screen(canvas)  # kept: draw writes into it
    assert said(paint(p, canvas))[:4] == ['new puzzle', 'gentle', 'steady', 'sharp']
    p.key(CENTER)  # a release: Centre on Gentle
    p.key(RETURN)
    assert p.s.paused == 2 and not api(fw)['eng_live']()
    p.key(RETURN)
    assert p.s.paused == 0
    p.close()
    assert not fw.var('engine__en', C.c_void_p).value and PLAY and E_CENTRE and PREV and NEXT
