# q2tuner: Radio on VampOS

Radio, Home's row under the Library on today's Vamp ([internals: Radio (Home)](internals.md#radio-home)), as a VampOS service: the FM stations that reach the Q2's place, each heard from its internet stream through today's simulated FM receiver ([internals: Radio static](internals.md#radio-static)). `q2tuner` serves [Q2RADIO/1](platform/radio.md) on `/run/vamp/radio.sock`; `q2ui` draws the dial and tells it where the needle is.

| What | Where |
| --- | --- |
| Source | `tuner/q2tuner.c`, `tuner/Makefile`; the receiver is today's `patch/fmrx.c` and `patch/tuner_core.c`, the fetch today's `q2radiofetch` (`patch/radiofetch.c`, `patch/radiofetch_core.c`); the stream's decoder is `q2player --decode` (`player/decode.c`) |
| In the image | `/usr/bin/q2tuner`, `/usr/bin/q2radiofetch`, the FCC and Census tables in `/usr/share/q2radio` (`assets/radio/`), the `q2tuner` service (`os/package/q2tuner`, `/etc/sv/q2tuner`); libcurl on the image's OpenSSL for `q2radiofetch` |
| Tests | `test/q2tuner.py` (this machine: `q2tuner` against stand-ins for the fetch, the decoder and Q2PLAY/1), `test/playd.py` `test_source_pcm_plays_the_fifo_the_holder_writes`, `test/player/run.py` `test_pcm_fifo_plays_as_a_song` and `test_decode_gives_48k_stereo_and_the_stream_s_titles`; today's receiver in `test/tuner.py` and `test/fmrx.py`, the fetch in `test/radiofetch.py` |

## What it does

- **The list.** At its start, and at `place` and `refresh`, it runs `q2radiofetch --out /tmp/q2tuner.list`, with `--zip` when the owner chose one. A cached list `q2radiofetch` writes at once is taken up as it comes, and a fresh one at its end; the FM rows in the band (87.9 to 107.9 MHz), 64 at most, are the dial, AM left in the file. A fetch that brings none says why: `offline` when Q2NET/1 says Wi-Fi is not connected, `place` when `q2radiofetch` found no location or no such ZIP, else `empty`. The list before stays until a new one comes.
- **The place.** `/mnt/mmc/Radio/.local/freq` (the needle in 10 kHz as decimal text, no line end) and `.local/zip` (five digits, no line end; gone for the network's place), today's Vamp's files, read at the start (93.1 MHz with none) and written when the needle has rested 350 ms and at `stop`, so the owner finds the station they left in either system.
- **The receiver.** As today's `patch/radio_tuner.c` drives `q2video -t`: the station within 0.04 MHz of the needle is the one it is on; its stream is loaded once the needle has rested 350 ms on it (turning through stations starts none) and kept 4 s after the needle leaves; on an empty channel a neighbour 0.2 MHz away at 70 dB or more splatters in; a station with no stream is a bare carrier at the edge of reception. The FM model (`fmrx_run`) runs a block of 512 frames at a time on a thread of its own, from a ring of two seconds of the stream once 250 ms of it is in (`tuner_take`); a stream that runs dry drops the carrier, the empty channel's hiss, until it is primed again.
- **A dead stream** is started again after 1, 2, 4 and 8 s and then every 15 s for as long as its station is tuned (`tuner_wait_ms`); until one sounds it reads `state=error receiver=1` (`receiver=0` is the player not given: [Q2RADIO/1](platform/radio.md)).

## The stream

A station's stream is decoded by `q2player --decode URL` ([player: Sources](player.md#sources) for what `q2player` opens), the player's own FFmpeg with its HTTPS, run as a child with its stdout a pipe: 48 kHz 16-bit stereo, paced by the ring. It opens with no cache, so a live stream starts at once, and reports the stream's ICY `StreamTitle` each time it changes as a `StreamTitle: TEXT` line on stderr, which `q2tuner` makes "Artist - Song" as today's `tuner_title` does (iHeart's `title="..",artist=".."` pairs, all capitals made title case).

## The sound

The receiver's output goes to `q2player` as a Q2PLAY/1 [audio focus](platform/playback.md#audio-focus) holder: the first `tune` (or `seek`) opens `q2playd`'s PCM FIFO, `/run/vamp/play.pcm`, writes a WAV header of no stated length into it, then sends `source pcm title=Radio` ([q2playd: A PCM source](playd.md#a-pcm-source)), and from then on writes what the receiver hears there, paced by the player's reads. `pause` and `resume` are Q2PLAY/1's; `stop` is `focus release`. A `focus lost` (the Library's Play takes the player, a stop from anyone) or the connection's end ends the receiver: `state=idle`, the needle kept. The FIFO's size is 16 KB, 85 ms, so a turn of the dial is heard within the player's own buffer of it.

**Decision: the player plays the receiver, rather than `q2tuner` opening the DAC while `q2player` lets it go.** One process owns the output, so Radio goes wherever the music goes (the DAC, a Bluetooth headset, the car, AirPlay's tap, the EQ and the volume, `q2player`'s DSP chain), and the Library's Play takes it back through the focus rules every other source follows; a second owner of the DAC would have to copy each output's rules and hand the device back and forth. The FIFO carries a WAV, which `q2player` already reads (FFmpeg's WAV reader takes a length of `0xffffffff` as "to the end"), so the player needed no new input, only `q2playd` the word `pcm`. The stream is decoded by `q2player`'s own code rather than a second copy of FFmpeg linked into `q2tuner`, which would add its libraries to the image again.

## Not here yet

- **`q2ui`'s Radio page**: the dial, the list, the ZIP entry, the volume band ([Q2RADIO/1: What q2ui owns](platform/radio.md#the-socket)).
- **The dial's click** under a source: Q2PLAY/1's `click wheel` is refused while a source holds the player ([Q2PLAY/1](platform/playback.md)), so while Radio plays the UI's click has no way in yet; today's receiver mixes it in itself (`tuner_click_mix`).
- **Smart Wi-Fi's hold**: today's Radio page keeps the Wi-Fi radio up (`smart_wake`); `q2tuner` holds nothing over Q2NET/1 yet.

## Needs a Q2

Whether the player keeps up with a pipe at 48 kHz on the MIPS core with the receiver beside it (today's `q2video -t` is one process), the latency from a `tune` to the sound changing, and a real station's stream through `q2player --decode`, HLS ones included (the player's FFmpeg has no HLS demuxer: `tools/player.py` `DEMUXERS`).
