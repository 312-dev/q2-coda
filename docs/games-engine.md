# The game engine

A small engine inside the UI payload for games drawn at the panel's refresh: a fixed 60 Hz step, a frame's input as one record, drawing straight into the screen's buffer inside the rects a step said changed, the Clicker's sounds, and sealed saves. It is `patch/engine.c` and `patch/engine.h`; `patch/engine_demo.c` is a scene that proves it and shows a game's four calls. Games (`patch/games.c`) is its page: the chooser lists the engine's games after its own three, and the pause menu is Games' pop-up.

This page is the design, the measurements behind it, the API, the budgets and the libraries considered. The older games (Vortex, Solitaire, Snake) are in [internals: Games](internals.md#games) and do not use the engine.

## Where it runs

**In the payload, on demo's UI thread.** The alternative, a program of its own in the root filesystem that takes `/dev/fb0` as `q2video` does ([internals: Videos](internals.md#videos)) or a card game's ([Card apps](internals.md#card-apps)), was weighed and set aside:

| Question           | In the payload                                                                                  | A separate program                                                                                                         |
| ------------------ | ----------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------- |
| Sound under music  | The Clicker's route: q2player mixes the sound into the song ([Key Tone](internals.md#key-tone)) | None. The player holds the one PCM (`hw`, no `dmix`), so a second program cannot open it while a song plays                |
| The user's library | In reach (the music quiz reads the library database and drives the player)                      | Would need a protocol to demo for every query and every play                                                               |
| Input              | The wheel's own thread and speed, keys and touch, already decoded                               | demo must stay the reader and forward each event as a datagram (what card games do), a pass of the UI loop late            |
| Text and theme     | Inter and the theme's faces through stock's canvas                                              | Its own font rasteriser and font files                                                                                     |
| Memory             | The game's state on demo's heap (2 to 8 KB a game)                                              | A second process: its own libc mappings and stacks, some hundreds of KB next to the player on a device with no swap        |
| Smoothness         | One paint a refresh, paced by the flush thread's wait for vertical sync (measured below)        | The same pacing at best: it would pan `/dev/fb0` and wait for the same sync                                                |
| Size               | 7.6 KB of the payload for the engine and its demo (below)                                       | Payload room spared, but 225 KB is all the root filesystem has free, and the forwarding code would still be in the payload |

Nothing the separate program offers is needed, and it loses sound under music outright. The payload's limit is the cost, so each game has a byte budget ([Budgets](#budgets)).

## The panel

The screen is `lcd_h0209s`, 320 x 375 physical, shown turned as 375 x 320. Its mode is in `module_driver/lcd_h0209s.ko`'s `fb_videomode`: refresh 60, 320 x 375, margins 24 and 20 (horizontal), 12 and 16 (vertical), sync lengths 20 and 2. That is 384 x 405 clocks a frame, and at 60 Hz 9,331,200 Hz, the "9.3 MHz pixel clock" of [hardware](hardware.md). So **the refresh is 60 Hz and a frame is 16.67 ms.** `ENG_HZ` is that number. ponytail: this is the driver's stated mode, not a measurement of a panel; no Q2 was on hand to time `FBIO_WAITFORVSYNC`. `tools/q2remote.py profile` on a development Q2 would settle whether the real figure is a little off 60.

The path a frame takes is stock's ([internals: Night Shift](internals.md#night-shift) describes the same path): AWTK paints each changed rect into the screen's `lcd_mem` buffer (375 x 320, BGRA8888), `lcd_end_frame` hands the frame to the flush thread, which turns it onto the page of `/dev/fb0` not on screen, pans to it (`FBIOPAN_DISPLAY`) and waits for vertical sync (`FBIO_WAITFORVSYNC`; `soc_fb.ko` is loaded with `pan_display_sync=1`). The UI thread's next paint waits for that flush, so **while the picture changes every pass, the UI loop runs once a refresh**: the emulator shows it, where a sync is a 16 ms sleep and the demo scene flips every 17 ms ([In the emulator](#in-the-emulator)). ponytail: seen in the emulator and read from stock's flush path, not timed on a Q2. If a Q2's loop came round sooner than its panel, the loop below would still step by the clock (its second case), a frame now and then shown twice. The engine does not flip pages or wait for sync itself; it rides this.

## The frame loop

`eng_frame` is an AWTK timer of `ENG_TIMER_MS` (4), so it is due at every pass of the UI loop. Each pass it looks at the time since the last pass (stock's millisecond clock):

- **15 ms or more** (`ENG_SNAP_LO`): the pass followed a paint, so the gap is whole refreshes. It is rounded to the nearest count of them, one step each: 16 and 17 ms are both one step, 33 is two, at most `ENG_MAX_STEPS` (4); time beyond that is dropped, so a stall never becomes a burst.
- **less**: nothing was painted, the loop came round early. The time is added to what is owed (`acc`, in 1/60000 s) and a step is taken when a whole one is owed.
- **the timer's first pass** is a step whenever it comes, so a turn-based game answers a key on the next pass.

So on a Q2, where a pass is one refresh, a game steps exactly once per displayed frame and never 0 or 2 by the millisecond clock's rounding: motion is even, with no interpolation needed. A step is always 1/60 s of game time; a game never reads a clock.

After the steps, each rect the game marked (`eng_dirty`, up to `ENG_RECTS`, 16; more join the last) is invalidated on the sheet. Stock paints each apart with the canvas clipped to it, and `games_paint` calls the game's `draw` once per rect through `eng_paint`. A step that marks nothing paints nothing.

`ringnav_sleep`'s idle sleep is off while the timer runs (`games_live`, `np_animating` in `patch/navigation.c`). A turn-based game (`ENG_STILL`) keeps the timer only after input and while its `step` returns 1; at rest there is no timer and the loop idles as on any page.

**Rests.** A game at rest takes no steps, so the time that passes then is counted for it: from the frame its timer stopped to the next input, the first step of the next frame gets it as `rested` (whole steps; the part of a step left over waits for the next rest). A rest stops counting while the screen is off (`eng_screen`, called by `ringnav_sleep` each pass the backlight is off and once when it is lit again) and at a pause (`eng_hold`), and one rest counts an hour at most. Sudoku's clock is its steps and its rests.

**Pausing.** The screen off or another window on top: `eng_frame` ends its timer and Games shows "Paused" (`engine_held`); Centre or Play/Pause resumes. Return opens Games' menu (Continue, Quit). Either way `eng_hold` stops the timer, gives the wheel back to ticks and calls the game's `pause`, which is where a game saves. Held Return is Home, as everywhere.

**Nothing is allocated in a frame.** `eng_open` makes one `calloc` of the engine's record and the game's state (`size`), freed by `eng_close`. The payload's scratch holds one pointer (4 bytes).

## Measurements

All on the demo scene, build `--dev --new-player`.

### On MIPS

`test/patch.py` runs the built payload under Unicorn and counts the payload's instructions (stock's text drawing and the flush are mocked, so these are the engine's and the game's own):

| What                                                                | Instructions |
| ------------------------------------------------------------------- | ------------ |
| A frame's step (ball, paddle, the wheel turning), the dearest of 60 | 511          |
| That frame with its changed rects painted (2 to 5 rects)            | 56,443       |
| The whole sheet painted (375 x 290: the start, a pause, a resume)   | 299,089      |

The suite bounds each a little above what it measured (600, 65,000 and 345,000), so a change cannot quietly make a frame dearer. The whole sheet is 2.75 instructions a pixel, nearly all of it the black fill (`eng_fill` sets four pixels a turn of its loop: one a turn cost 6.5 a pixel, 703,036 for the sheet); a frame of play repaints two to five boxes of about 15 x 15 px.

**In time.** [Night Shift](internals.md#night-shift)'s scan costs 9 to 20 instructions a pixel and a full screen of it takes 2 to 3 ms on a Q2, which is 1.3 to 1.9 ns an instruction; 2 ns is used here, on the safe side. The demo's dearest frame is then 0.11 ms of the 16.67 ms a refresh allows, and a whole-sheet paint 0.6 ms. For scale, a Cover Flow frame is bounded at 6.45 million payload instructions (`test/patch.py`). ponytail: instructions are not time (cache misses on a 480 KB buffer, the other core's work); the figure is an estimate until a Q2 times it, and the bounds are in instructions because those can be tested.

### In the emulator

`q2-emu` runs the same `demo` under QEMU; its shim answers `FBIO_WAITFORVSYNC` with a 16 ms sleep and counts every page flip. A capture of the demo scene playing (`design/games/capture.py`, which records each flip's time and frame; the video is `design/games/engine-demo.mp4`):

| Capture                      | Flips a second | Gap between flips: median | 95th | 99th | Longest | Over 34 ms |
| ---------------------------- | -------------- | ------------------------- | ---- | ---- | ------- | ---------- |
| 6 s, the ball alone          | 58.3           | 17.0 ms                   | 18.1 | 20.1 | 33.7 ms | 0          |
| 10 s, the wheel and a finger | 58.6           | 16.9 ms                   | 17.9 | 20.5 | 44.2 ms | 1          |

The shim's sleep is 16 ms plus the frame's work, so about 58 flips a second is the emulator's ceiling, not the engine's: a median gap of 17 ms means the loop painted at every sync the shim gave it. The longer gaps, one of them 44 ms, came with the host busy (its load average was about 5, other builds running beside the capture); nothing here tells them apart from a slow frame of demo's, so they are stated, not explained away. A gap is whole steps to the engine (25 ms or more is two), so the ball's place stays true to time; nothing drifts.

### Measuring

- MIPS: `python3 test/patch.py BUILD` prints `Game engine on MIPS: ...`. A new game adds its own scripted second there with its own bounds.
- Emulator: `python3 capture.py EMU_DIR SECONDS OUT.mp4` beside a running emulator copy, with the game on screen.
- Host: `python3 -m pytest test/fw/test_engine.py` (the loop's steps for each gap, input, rects, drawing, saves, the demo).

## API

`patch/engine.h` is the reference; this is the shape.

```c
struct eng_game {
    const char *name;
    unsigned size, flags;                                 /* state bytes, zeroed; ENG_RAW, ENG_STILL, ENG_FULL */
    void (*init)(void *state, int h);                     /* h: the sheet's height */
    int (*step)(void *state, const struct eng_input *in); /* 1/60 s; 1 while something moves */
    void (*draw)(const void *state, struct eng_surface *s);
    void (*pause)(void *state);                           /* may be 0 */
};
```

A game is one such record, listed in `eng_games[]` (`patch/engine.c`) before `eng_demo`. `eng_count` is what Games lists; the demo is counted only in a `--dev` build with `[Q2POD] ENGINEDEMO=1` in `config.ini`.

### Input

`struct eng_input`, one a step. A frame's edges and travel go to its first step; what is held stays.

| Field                         | Meaning                                                                                                                                                                               |
| ----------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `held`, `pressed`, `released` | bits `ENG_CENTRE`, `ENG_PLAY`, `ENG_PREV`, `ENG_NEXT`, `ENG_TOUCH`. A press comes from `ringnav_keydown` (`games_keydown`), so a held button is known and stock makes no click for it |
| `ticks`                       | the wheel's detents, clockwise positive (the wheel's sensitivity setting applies, as in a list)                                                                                       |
| `fast`                        | the same with each tick worth 1 to `ENG_ACCEL_MAX` (10) by the wheel's speed: the volume's curve ([Wheel volume](internals.md#wheel-volume)), Rockbox's `(speed / 270)^4`             |
| `wheel`                       | with `ENG_RAW`: raw travel, 200 a turn, clockwise positive, read from the wheel's own thread (`wheel_travel`); no ticks then                                                          |
| `tx`, `ty`                    | the finger on the sheet while `ENG_TOUCH` is held or just released                                                                                                                    |
| `rested`                      | `ENG_STILL`: the steps of time that passed at rest, the screen lit, since the last step ([Rests](#the-frame-loop))                                                                    |

Return never reaches a game. A game that sets neither flag gets ticks and runs its timer always.

### Drawing

`draw` gets a `struct eng_surface`: the screen's pixels, the sheet's origin, and the rows and columns of this paint. It paints its whole scene, background first; every call clips, so the cost is the changed part's. Coordinates are the sheet's, colours `0xRRGGBB` as they reach the screen (Light Mode does not flip them; Night Shift still warms them, as it reads every pixel written).

| Call                    | Draws                                                                                          |
| ----------------------- | ---------------------------------------------------------------------------------------------- |
| `eng_fill`, `eng_blend` | a box, solid or at an alpha of 255                                                             |
| `eng_disc`              | a disc with a smoothed edge, its centre and radius in 16.16: it moves by sixteenths of a pixel |
| `eng_round`             | a box with round corners, smoothed                                                             |
| `eng_mask`              | an 8-bit mask in one colour: a sprite's shape or a glyph of the game's own                     |
| `eng_glyph`             | a packed mask in one colour (below), its top left at `x`, `y`                                  |
| `eng_ring`, `eng_line`  | a ring or a stroke, smoothed by distance, places and widths in 1/16 px; the ring at an alpha   |
| `eng_text`              | ASCII in the theme's face through stock's canvas (left, centred or right); returns its width   |
| `eng_inset(y)`          | not a drawing: the columns the glass's 80 px corners hide at each end of the sheet's row `y`   |

A buffer that is not stock's 375 x 320 BGRA8888 `lcd_mem` (a window animation's snapshot of another layout) is left as stock drew it.

**Packed masks.** `eng_glyph` reads a mask `tools/game_art.py` packed: its width and height, a byte each, then 4-bit nibbles left to right and top to bottom, across rows: 1 to 14 is one pixel of that alpha (of 15), 0 and 15 a run of clear or solid pixels whose length less one is the next nibble. A glyph's edge costs half a byte a pixel and its clear and solid stretches a byte for up to 16, so Sudoku's 110 digits, letters, words and stamp are 8,859 bytes (and 220 of offsets) against 30,153 at a byte a pixel. Solid pixels are stored, edges blended; rows above the clip are read past and the mask stops at the clip's last row.

### Full screen

A game with `ENG_FULL` has the whole 375 x 320 screen: while it is open Games hides the status row (the window manager paints that over every window, so it cannot be painted under), moves its page over the row's place, makes the sheet 375 x 320 and gives `init` an `h` of 320, so `eng_inset` covers the glass's top corners too. At a pause (the screen off, another window on top, Return's menu) the status row shows again, with its clock and battery, and it hides when the game runs on; leaving the game or closing Games puts the page back under it (`full_screen`, `bar_shown` in `patch/games.c`). Sudoku is the first game with the flag; any other may set it.

### Sound

`eng_sfx(ENG_SFX_TICK | ENG_SFX_TAP | ENG_SFX_ALERT)` plays one of the Clicker's three sounds by the Clicker's route (`clicker_route`): mixed into the song by q2player while one plays, the buzzer's click otherwise, nothing with the Clicker off. The music is never paused, ducked or reopened.

ponytail: three sounds, and the buzzer has one. Sounds of a game's own belong in q2player's table (`SOUNDS` in `player/output.c`, a pitch, a length and a decay each, made at first use): add kinds there and names to `mcl-click`, with `test/player/run.py`'s click tests extended; no payload bytes beyond the names. Not done here: it is a player change with its own tests, and one for all five games rather than per game.

### Saves

`eng_load(name, buf, size, magic)` and `eng_save`: the file is `/mnt/data/game-NAME`, its first word the magic, its last the FNV-1a of the rest (`games_seal`, `games_ok`), written to `NAME.tmp`, flushed, `fsync`ed and renamed over (`blob_io`). A power loss leaves the old file or the new one; a torn, foreign or missing file reads as no save, the buffer zeroed. The write waits on flash, so it belongs in `pause` or at a game's end, never in a frame of play. A failed write toasts "Couldn't save".

### Fixed point

`fx` is 16.16: `FX()`, `FX_INT`, `fx_mul` (a 64-bit product, one `mult` on MIPS), `fx_div` (32-bit, exact to 8 fraction bits, for |a| under 128). `eng_sin`, `eng_cos`, `eng_atan2` (1024 a turn) and `eng_sqrt` are Vortex's tables. The X2000 has an FPU and the payload uses `float` where stock's vector canvas wants it, but a game's `step` and `draw` stay in integers: results are then the same on the host tests, under Unicorn and on the Q2, and a test can assert a ball's place exactly.

## The demo scene

`patch/engine_demo.c`: a ball (a 6 px `eng_disc` at 2.25 and 2.5 px a step, so its edge moves by parts of a pixel) bouncing in a field, a paddle the raw wheel moves 2 px a position, a finger places and Previous and Next push; Centre changes the speed of the next serve, Play/Pause leaves (`eng_quit`), a paddle hit clicks and counts, a miss beeps and serves again, and the best count is saved at a pause (`/mnt/data/game-demo`). A frame marks the ball's old and new box, and the paddle's when it moved: 2 to 5 rects of about 15 x 15 px.

To see it: a `--dev` build, `ENGINEDEMO=1` under `[Q2POD]` in `/mnt/data/config.ini`, then Library > Games > Engine Demo.

## Budgets

**The payload** may hold 1,048,576 bytes of code and constants. With the engine and its demo, `patch_bytes` is 982,392 (build `--dev --new-player`), so 66,184 bytes are free. The engine is 5.9 KB of code and constants (`engine.o`), the demo 1.7 KB; with Sudoku's rests and the four-pixel fill it is 6.3 KB.

| Game (see [Games](#games)) | Payload bytes | Heap (`size`) | A frame, worst (instructions) | Whole sheet |
| -------------------------- | ------------- | ------------- | ----------------------------- | ----------- |
| Brick breaker (Bricks)     | 9 KB          | 2 KB          | 600,000                       | 2,000,000   |
| Turret shooter             | 9 KB          | 4 KB          | 600,000                       | 2,000,000   |
| Music quiz                 | 8 KB          | 8 KB          | 600,000                       | 2,000,000   |
| Klondike solitaire         | 12 KB         | 2 KB          | 600,000                       | 2,000,000   |
| Sudoku                     | 8 KB          | 2 KB          | 600,000                       | 2,000,000   |
| **All five**               | **46 KB**     | one at a time |                               |             |

- **A frame's hard limit is 2,000,000 instructions** of the payload's own (about 4 ms by the estimate above) for the step and every rect's paint together; 600,000 is what a game is held to, so stock's own painting of the same rects, the flush's turn of them onto the framebuffer and the loop's polls keep the rest of the 16.67 ms.
- **Heap** is one game's at a time, freed on leaving it. The device has little to spare next to the player; 8 KB is the most any game is given.
- **Scratch** (131,072 bytes, about 31 KB free): the engine uses 4. A game uses none: its state is the heap's.
- **The root filesystem** (50,688,000 bytes) is not used by the engine at all.
- The older games are in `games.c.o`. Its Sudoku was retired ahead of the engine's, which gave back 4,592 bytes (`patch_bytes` 989,736 with Bricks, 985,144 without the old Sudoku); retiring its Solitaire once the engine's exists would give back more.

## Games

Each game built on the engine gets a subsection here: its file, rules in a paragraph, its save, and its measured frame figures. The briefs they are built from are in the emulator project's `design/games/BRIEFS.md`.

Every one is an original game in its genre. None reproduces an Apple iPod game's name, screens, art, sounds or level layouts; the briefs say what makes each its own.

### Bricks

`patch/game_bricks.c` (`eng_bricks`, `ENG_RAW`), Games' first engine row in every build. A paddle along the bottom, a ball, and above them a lattice of hexagon-packed discs: seven offset rows of 16 and 15 cells of radius 8 at a 20 px pitch across and 17 down, so a rebound comes off a curved face and the ball's heading keeps changing. A white cell takes one hit; a grey (`#ABABAB`) takes two and turns white at the first; the level's one Accent Blue keystone, broken, takes its six neighbours with it (`around`, either row parity). A cell broken scores the level's number, so the score is cells broken times the level. Clearing the lattice is the next level; a miss costs one of three lives, and the last ends the game. The score line is the sheet's top row: the score in Inter 15 px at the left, the lives as three small discs at the right, both drawn in from the glass's corner (`eng_inset`).

**Levels** are made, not drawn: `build` takes the game's seed (`rand_below` at a new game) and the level number alone, picks one of four masks mirrored about the middle column (a diamond, solid or hollow; a ring; twin columns; chevrons) in turn from the seed, draws its sizes from an xorshift of the two, makes greys more often as the levels go (one cell in 8 at level 1, one in 2 from level 7), and puts the keystone on the middle column where that has a cell. A mask that leaves under 12 cells is drawn again; the eighth try fills the lattice, so no level is empty. The ball's speed is 2.5 px a step at level 1 and 0.15 more a level, to 5.

**The ball** is 16.16 fixed point, its heading 1024 a turn and its speed a scalar, so a rebound never changes its speed. `travel` sweeps its path for the step against the cells within two rows and two columns of its place on the lattice (at most 25), the walls and the paddle's top, in 1/64 px with the quadratic solved in 64-bit products and 32-bit divisions: the first contact stops it there, turns it (a cell's face mirrors it about the normal, `eng_atan2`), and the rest of the step goes on, four contacts a step at most. A ball at 5 px a step meets a cell 13 px out from its centre, so it cannot pass one between steps. No heading is shallower than 15 degrees from the horizontal (`steep`). The paddle sets the way out by where it was hit: straight up in the middle, 60 degrees from vertical at its ends.

**Controls.** The raw wheel moves the paddle 2 px a position, no acceleration; Previous and Next held, 4 px a step; a finger, to its x. Centre launches from Ready (the ball rides the paddle a third of its width out, alternating sides) and plays again after the end. Play/Pause does nothing.

**Screens.** Ready shows "Level N" and "Centre to launch" (Text Tertiary) under the lattice. Clearing the lattice fades the next one in over 20 frames: each row takes 4 of them, the rows starting in turn, so a frame repaints two rows at most, their discs drawn in their colours scaled toward black (`dim`). The brief asked for the fade by `eng_blend` over the drawn rows; that measured 634,287 instructions for its dearest frame, over the 600,000 a frame may, so the colours are scaled before drawing instead, which looks the same and skips a pass over the rows' pixels. The end shows the score, the best (or "New best") and "Centre: play again". Pausing is the engine's.

**Sound** is the Clicker's three as rhythm: a tick off the paddle and for a grey's first hit, a tap for a cell broken, two taps six frames apart for the keystone, three ticks for a level cleared, the alert for a miss.

**Save:** `/mnt/data/game-bricks`, `BRK1`: the best score and the best level, written at the game's end when either was beaten (and tried again at a pause if that write failed), never during play. A save with a best over 99,999,999 or a level over 99 reads as none. An unfinished game is not kept.

**Frames.** A frame of play marks one rect for the ball's old and new place and one for the paddle's when it moved, a broken cell one more, the score line one; the keystone's seven are one joined rect. Measured on build `--dev --new-player`:

| What                                                       | Instructions (MIPS, payload) | Bound in `test/patch.py` |
| ---------------------------------------------------------- | ---------------------------- | ------------------------ |
| A frame's step, the dearest of a scripted second of play   | 1,345                        | 1,600                    |
| That second's dearest frame with its changed rects painted | 31,490                       | 37,000                   |
| The keystone taking its six neighbours, painted            | 128,118                      | 150,000                  |
| The dearest frame of the next level's fade, painted        | 150,656                      | 175,000                  |
| The whole sheet with a full lattice                        | 807,261                      | 950,000                  |

In the emulator, 10 s of play (`design/games/bricks/bricks-play.mp4`, a finger following the ball, `bricks/autopilot.py`): 58.2 flips a second, median gap 17.03 ms, longest 24.1 ms, none over 25 ms, with the host's load average near 8. Ready and the end paint nothing while nothing moves, so a capture that waits there shows a long gap between flips that is the game at rest, not a slow frame. The payload grows by 7,344 bytes over the engine's build (989,736 against 982,392), of the brief's 9 KB; the state is 208 bytes of the brief's 2 KB; no `.scratch`.

### Sudoku

`patch/game_sudoku.c` (`eng_sudoku`, `ENG_STILL`, `ENG_FULL`), Games' second engine row, drawn as "The Evening Puzzle": the puzzle page of an evening paper over the whole screen ([Full screen](#full-screen)), its design and mockups in the emulator project's `design/games/sudoku/` (`STYLE.md`, `SPEC.md`, layout B). Standard 9 x 9 Sudoku, every puzzle made on the Q2 with exactly one solution, at one of three levels:

| Level  | Emptied while                                                          | Stops at | Its last test                         |
| ------ | ---------------------------------------------------------------------- | -------- | ------------------------------------- |
| Gentle | naked singles (a cell with one digit left) alone still solve it        | 36 clues | none                                  |
| Steady | singles, naked and hidden (a digit with one place in a unit), solve it | 30 clues | naked singles alone must not solve it |
| Sharp  | a solver that counts solutions, stopping at 2, finds exactly 1         | 24 clues | singles alone must not solve it       |

**The generator** fills an empty grid by randomized backtracking (`sv_search` with a seed: the cell with fewest digits left next, its digits in a random order), shuffles the 41 symmetric pairs of cells (`i` and `80 - i`, the centre alone), and empties them in turn, putting a pair back when the level's test fails, until the level's clue count is reached or no pair is left. A puzzle that singles solve is unique (each placement is forced), so Gentle and Steady need no count; Sharp runs singles first, which leave the solutions as they were, and counts to two (`sv_search`, lowest digit first) from where they stopped. A puzzle that fails its level's last test is thrown away for a fresh grid (`S_TRIES`, `S_LATE`): after 9 grids, or once the puzzle has taken 135 slices of work, the last is kept whatever it is: 7 of the host test's 200 Sharp puzzles are kept so, unique but solvable by singles. All of it is one resumable state machine (`gen_run`) with the search's stack a fixed array in the state: a step does `S_WORK` (7,200) units of work, each about 15 and at most about 20 payload instructions on MIPS (a cell looked at is 1 and half a unit for each of its digits counted, a digit tried or taken back 6 and a random draw 40 more, a grid loaded 200, a pass of naked singles 160 and 20 a unit for hidden ones), so no frame is late, and a sliced run makes the same puzzle as an unsliced one from the same seed. Meanwhile the levels stay up with a 2 px progress rule under them (the pairs tried, of 41).

**Entry.** The wheel moves the cursor through the cells in reading order (`fast`, so a quick turn crosses the grid); Previous and Next jump a box, keeping the place in the box. Centre on a cell that is not a clue opens the dial: a sticky note 122 px square in the 4 x 4 block of cells that shares neither the cursor's row nor its column (centred at x 106 or 269, y 78 or 242), the nine digits round a pen ring, 1 at the top. Digits the cell's row, column and box clues already hold are struck and skipped by the wheel; the dial opens on the cell's entry, else the last digit placed, else the first it can take. Centre writes the picked digit in pen and puts the dial away; Previous or Next puts it away with nothing written; Play/Pause switches the dial between pen and pencil (the hub's digit turns graphite over NOTE), and in pencil Centre notes or un-notes the digit with the dial left open. The pencil stays until Play/Pause on the dial again. A digit written leaves the notes of its row, column and box. With the dial away, Play/Pause clears the cell's entry, then its notes; held `S_HOLD` (45) steps it opens the levels, the puzzle kept until a new one is made. A finger on a cell moves the cursor there and opens its dial; on a dial digit it writes or notes it; off the note it puts the dial away. Return is the engine's pause menu.

**The dial offers the clues' digits only, not the entries':** an entry is the player's, and may be wrong, so two entries may clash; that is what the red is for. A clash with a clue cannot be placed from the dial.

**The page.** The grid fills the height: 33 px cells from x 39, y 12, 2 px box rules and 1 px cell rules, the left margin the paper's running head set sideways with its rule (the generator's progress, filled from the foot), the right margin a tally of the digits (struck once the board holds nine of one), the time in pen, the level in type and the slips in red. Clues are printed (Libre Baskerville Bold), entries handwritten in blue pen (Patrick Hand) half a pixel off centre, notes small graphite digits in their ninth of the cell; the cursor is a yellow highlighter in a blue pen box, its row, column and box take a pale wash and every other cell holding its digit a blue one. A clash is written red and circled, the clue it clashes with underlined twice in red, and each one placed counts a slip (`slips`, kept in the save). A unit filled with nine different digits (never checked against the solution) takes a green highlighter wave, a cell each `S_WAVE` (3) steps. Finishing stamps the page SOLVED in red and shows the time, the best or "new best!" and the level on a sticky note. A pause lays a desk blotter over the grid, so it is not free thinking time. The digits and words are packed masks (`patch/game_sudoku_art.inc`, made by `tools/game_art.py` from the four fonts the design names; [Packed masks](#drawing)); the paper's grain is a few flecks a row from a hash of the row, so a part repaints as it was; circles and strokes are the engine's `eng_ring` and `eng_line`. Each cell's look is a key (`look`: its washes, its digit and the digit's kind, an underline, its notes), kept from the last paint; a step recomputes the 81 and marks each row's changed span (2 px wider for the cursor's box), the margin when its second, tally or slips change, and the dial's hub and two digits when it turns, so a step paints only what moved. **The wash a step behind:** when the cursor moves, that step takes the old row, column and box wash and their twins off and moves the cursor's box; the next puts the new ones on (`wash`, `wcur`), so no frame repaints both. Every colour is in `sty`. Nothing blinks; a frame is painted only after input or while something moves.

**The clock** is the steps of play and the engine's rests between them ([Rests](#the-frame-loop)): it stops at a pause and while the screen is off. ponytail: the margin's time is repainted at a step, and an `ENG_STILL` game takes none at rest, so between moves it shows the time as of the last one; a once-a-second wake from the engine would keep it running. Finishing (every cell the solution's) stamps the page and shows the time, the level's best or "new best!", and the level; three taps play; Centre goes to the levels.

**Sound:** a tap for a digit placed, the alert for one that clashes, a tick for a note, three taps six steps apart for a finished puzzle. ponytail: the design's ten sounds (a pen's tap, a pencil's tick, rising notes for a finished unit, the stamp) need q2player's `SOUNDS` table ([Sound](#sound)); until then these are the Clicker's three.

**Save:** `/mnt/data/game-sudoku`, `SDK1`, 436 bytes: the clues, the solution, the entries, the notes (9 bits a cell), the cursor, the level, the slips, the elapsed steps, whether it is finished, and each level's best. Written at a pause when anything changed since the last write, and when a puzzle is finished. On load it is checked whole before use: the solution a full grid, each clue the solution's digit, no entry on a clue, entries 0 to 9, notes 9 bits, the cursor on the grid, times under 99 hours; anything else reads as no save. The old `games.c` Sudoku's `/mnt/data/ringnav-sudoku` is not read or touched.

**Frames.** A step of entry recomputes the 81 looks (about 28,000 instructions) and marks each changed row's span; the ring's backdrop is drawn a row of pixels at a time on the rows being painted (`eng_disc`, which smooths every pixel of its box, made a frame cost 634,822). Measured on build `--dev --new-player`:

| What                                                                          | Instructions (MIPS, payload) | Bound in `test/patch.py` |
| ----------------------------------------------------------------------------- | ---------------------------- | ------------------------ |
| A generator slice, the dearest of three Sharp puzzles and a Gentle one        | 142,230                      | 150,000                  |
| That frame with its progress rule painted                                     | 157,569                      | 175,000                  |
| The dearest frame of a scripted second of entry, painted                      | 230,539                      | 270,000                  |
| The dearest made on purpose: every row changing (195,849), the ring (255,131) | 293,509                      | 340,000                  |
| The whole sheet                                                               | 418,454                      | 480,000                  |
| Frames to make a Sharp puzzle, the most of three (22, 152, 46)                | 152                          | 180                      |

**Size.** The payload grows by 10,528 bytes over the build without the old Sudoku (995,672 against 985,144; 5,936 over the Bricks build, the old one's 4,592 given back), of which `game_sudoku.o` is 10,120 and the engine's rests and four-pixel fill 380 (`engine.o` 6,264). That is over the brief's 8 KB, and this is not trimmed to fit: the generator (the search, the singles that grade the levels and the resumable steps with their work counted) is about 2.8 KB, drawing the board, the ring and the levels about 3.2 KB, entry with its touch targets and the steps about 2 KB, and the rest the save's checks, `init` and the finish (MIPS `-Oz`, measured with inlining off). The state is 1,952 bytes of the brief's 2 KB (the units' tables are built into it at `init`, not kept as constants); no `.scratch`.

**Making a puzzle**, in slices of `S_WORK` (a frame each), from the host test's 200 a level (`test/fw/test_game_sudoku.py`; a slice there is the same work as on MIPS):

| Level  | Frames: median | 99th | Most | Clues    |
| ------ | -------------- | ---- | ---- | -------- |
| Gentle | 4              | 6    | 6    | 35 to 36 |
| Steady | 8              | 26   | 38   | 29 to 32 |
| Sharp  | 51             | 155  | 160  | 23 to 31 |

So the slowest Sharp puzzle of the 200 takes 2.7 s at 60 frames a second, within the brief's 3 s; the test bounds every one at 180 frames. In the emulator a Sharp puzzle made in 31 frames, 16.3 to 20.4 ms apart, median 17.1 ms (`design/games/sudoku/sudoku-play.mp4`, recorded in real time by `sudoku/record.py` on a build before the ring's spans, the host's load average near 6). Between inputs nothing is painted, so the clip's long gaps between flips are the game at rest.

## Libraries

Looked at for vendoring. The project is GPL-3.0, so MIT, BSD, zlib, public domain and GPL-2.0-or-later code could all be taken; none is, because each need is smaller than the library that meets it.

| Need                          | Candidate                                                           | Licence               | Size                                                            | Verdict                                                                                                                                                                                                                  |
| ----------------------------- | ------------------------------------------------------------------- | --------------------- | --------------------------------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------ |
| Fixed-point maths             | [libfixmath](https://github.com/PetteriAimonen/libfixmath)          | MIT                   | Q16.16 in C; its caches are 32 KB and 80 KB unless compiled out | No. Two inline functions and Vortex's 257-entry sine and arctangent tables, already in the payload, are the whole need                                                                                                   |
| Physics and collision         | [Chipmunk2D](https://github.com/slembcke/Chipmunk2D)                | MIT                   | a rigid-body engine in floating point, over 100 KB compiled     | No. Far past the payload's room, and nothing here is a rigid body                                                                                                                                                        |
| Collision tests only          | [cute_c2](https://github.com/RandyGaul/cute_headers)                | zlib or public domain | one header, floating point                                      | No. A disc against a disc and a disc against a box are a few integer lines each, exact and testable in fixed point                                                                                                       |
| Sudoku solving and generating | [kudoku](https://github.com/attractivechaos/plb/tree/master/sudoku) | MIT                   | 190 lines of C, integers only, one `calloc` of its matrix       | No, but the nearest to a yes. It solves by exact cover; the game needs a solver that counts to two solutions and can stop and resume between frames, which is a different loop. A bitmask backtracker is under 100 lines |
| Sudoku generating             | [QQWing](https://qqwing.com)                                        | GPL-2.0-or-later      | C++                                                             | No. The payload is C with no C++ runtime                                                                                                                                                                                 |
| Klondike solvability          | [Klondike-Solver](https://github.com/ShootMe/Klondike-Solver)       | MIT                   | C++; searches up to 5,000,000 states by default                 | Not in the firmware: that search does not fit a Q2's memory. Solvability is checked offline by a small solver in the test tree, and the firmware carries a table of seeds it solved (512 bytes)                          |
| Sprite and shape blitting     | [olive.c](https://github.com/tsoding/olive.c)                       | MIT                   | one header                                                      | No. `eng_fill`, `eng_blend`, `eng_mask`, `eng_disc` and `eng_round` are 150 lines, clip to the rect being painted, and write the screen's own pixel format                                                               |
| Random numbers                | [PCG](https://www.pcg-random.org)                                   | Apache-2.0 or MIT     | a few lines                                                     | No. `rand_below` (xorshift, `patch/playback.c`) is already there and is enough for deals and levels                                                                                                                      |
| Whole games to port           | [Rockbox](https://www.rockbox.org)'s plugins                        | GPL-2.0-or-later      | each tied to Rockbox's plugin API and LCD model                 | No. Compatible, but a port brings the API with it, and these games are designed for this screen and wheel                                                                                                                |

The licences of libfixmath, kudoku, cute_headers and Klondike-Solver were read from their repositories on 2026-11-15; the others are as their projects state them. Chipmunk2D's size is an estimate, not a build for MIPS.
