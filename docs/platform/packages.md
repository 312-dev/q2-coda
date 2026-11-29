# Packages: the app manifest

An app is a folder `.<id>` on the card (`<id>` of `a-z`, `0-9` and `-`) holding a `q2app` manifest and its files, installed from a zip that a signed list pins by SHA-256 ([internals: Q2 Shelf](../internals.md), [roadmap: App model and packages](../vamp-os.md#app-model-and-packages)). `q2app` is `key=value` lines (a trailing `\r` is dropped; `#` lines are comments). `q2pkgd app-check DIR` checks a folder against this page and says what the app is and may do, or the first thing wrong; it installs nothing.

## The manifest

| Key | API | What |
| --- | --- | --- |
| `name=` | 0, 1 | The app's name as rows show it. Required |
| `api=` | 1 | The lowest Vamp API it needs, a number. This VampOS serves API 1; an app asking for more is refused, not run half-working |
| `version=` | 1 | Dotted numbers (`1.4.2`) |
| `kind=` | 1 | `browse` (serves pages the system draws), `toolkit` (draws with `libvampui`), `game` (takes the canvas), `service` (runs in the background), `theme`, `language` (data alone), `provider` (lyrics, covers, scrobbling answers) |
| `entry=` | 1 | The program, a file in the folder, then plain arguments, run with no shell: no `/` at its start, no `..`, none of `` \| & ; < > $ ` \ " ' * ? ( ) { } ``. Every kind but `theme` and `language` needs one; those two have none |
| `permissions=` | 1 | Comma-separated, from the table below |

A manifest with none of `api=`, `version=`, `kind=`, `entry=` and `permissions=` is an **API 0** app: today's card apps (`catalogue=1`, `covers=1`, `lyrics=1`, `resume=1`, `more=`, and the rest of their words, [internals: Card apps](../internals.md)), run as today. API 0's own keys are not checked here.

## Permissions

| Permission | Lets the app | Its service |
| --- | --- | --- |
| `playback` | Read Now Playing, transport, the queue, the volume ([Q2PLAY/1](playback.md)) | `q2playd` |
| `library` | Read the library ([Library 1](library.md)) | `q2libd` |
| `library-write` | Fetch a song's lyrics onto the card (Q2LIB/1 `lyrics fetch`); add a song to the Q2's playlists (`playlist add`); ratings (a later Library) | `q2libd` |
| `settings` | Read and set the screen, brightness, USB mode, standby ([Q2SYS/1](system.md)) | `q2sysd` |
| `network-hold` | Hold the radio up while it works, and read Wi-Fi's state ([Q2NET/1](network.md)) | `q2netd` |
| `bluetooth` | Read Bluetooth's state, turn it on and off, scan, pair, connect, choose the codec ([Q2BT/1](bt.md)) | `q2btd` |
| `screen` | Take the framebuffer and raw input while in front: a `game`'s alone | `q2ui` |
| `music-files` | Read and write the card's music folders | the card |
| `background` | Run when it is not in front, under the supervisor: every `service` needs it | `q2pkgd` |
| `notices` | Show a toast ([Q2UI/1 notices](notices.md)) | `q2ui` |
| `ask` | Ask the owner a question on a confirmation card ([Q2UI/1 notices](notices.md)) | `q2ui` |

## Users and groups

Each permission is a group of that name (gids 2000 to 2009, `perm/q2perm.h`). `q2pkgd app-add DIR` gives an API 1 package a user, `app-<id>` (uids from 10000; the id at most 27 bytes, so the name fits 32), in its own group and in the group of each permission its manifest names, and a data folder `/mnt/data/vamp/app/<id>` (mode 0700, its own); it is recorded in `/mnt/data/vamp/apps`, `<id> <uid> <permissions>` a line. Added again (an update), it keeps its uid and takes the manifest's permissions as they now are. `app-remove ID` keeps its line, marked `-`: the uid and the data folder stay that package's, and no later package is given them. An API 0 app gets no user and runs as today.

The image's `/etc` is read-only, so `/etc/passwd` and `/etc/group` are links to `/run/vamp/passwd` and `/run/vamp/group` (`os/board/q2/post-fakeroot.sh`; the image's own users, Buildroot's, are `/etc/passwd.base` and `/etc/group.base`). rcS copies the `.base` files there at its start and, once `/mnt/data` is mounted, runs `q2pkgd accounts`, which writes both again with each package's user and each permission's group listing its members.

`q2pkgd app-run DIR` starts an added package's entry as its user: the groups of the permissions recorded at `app-add` (what the owner approved, not what the manifest says now), then its gid and uid, in its folder with `HOME` its data folder; if any of those fails, or uid 0 could be taken back, it runs nothing.

**Enforced at run time**: Q2PLAY/1 (`playback`), Q2SYS/1 (`settings`), Q2NET/1 (`network-hold`) and Q2LIB/1 (`library`; and `library-write` for `lyrics fetch` and `playlist add`, which it answers `err permission` with the connection kept). Each answers the hello of a caller that is not root and whose user `/etc/group` does not list in its group with `err permission`, closes the connection, and logs `refused uid N (app-x): no playback permission`. The caller's uid is `SO_PEERCRED`'s, fixed when it connected; its user and groups are read from the files, not from the process, so a package cannot give itself a group. Each socket is mode 0660 and its group's. **Not yet enforced**: `library` on the library's two SQLite files, which any process can read until they are the group's and 0640, `music-files` (the card is FAT or exFAT, with no owners: all or nothing, and today all), `screen`, `notices` and `ask` (`q2ui` serves no socket yet), and `background` (`q2pkgd` stops an app without it as it leaves the front, [The app in front](#the-app-in-front), but `q2ui` does not yet say which app is in front, so until it does nothing is stopped for leaving). Whether the Q2's kernel offers what would hold an app further (mount and network namespaces, cgroups, seccomp) is a question for the Q2 ([vamp-os-base: Needs a device](../vamp-os-base.md#needs-a-device)); without network namespaces or netfilter's owner match, network access cannot be withheld.

**Tests.** `python3 test/perm.py` (pytest): each of the three services, built for this machine, refusing and logging a caller whose user lacks its group or whose uid has no user, and letting a member in; and, with a service in a user namespace of its own (`bwrap --unshare-user --uid N`, where the suite's connections arrive as uid N), root let in with no groups and each package's uid, from `q2pkgd app-add`'s files, reaching only the services it was given, and a removed one's refused. Of `q2pkgd`: the users, groups and registry `app-add` writes byte for byte, the data folder's mode, the same uid on a second add, a removed package's uid kept from the next, an API 0 app and a bad manifest given none, `accounts` with no packages, and `app-run` starting nothing when it cannot become the package's user. Copies without root's exception, without the members' check, with no members written, with a removed uid given away, with `app-run` going on past a failed `setgroups`, with a data folder others can read, with one service's check left out or checking the wrong group each fail it (`Q2PERM_DIR` for a copy of `perm/`, and each service's `*_SOURCE`). On this machine a service and its client have one real uid between them, so no test here tells `SO_PEERCRED`'s uid from the service's own: a Q2, where the services are root and a package is not, does ([vamp-os-base: Needs a device](../vamp-os-base.md#needs-a-device)).

## Starting and stopping: Q2PKG/1

`q2pkgd` is the launcher: it owns the packages, their users and groups and their permissions, so it alone starts and stops them (the owner's ruling, 2026-11-27). `q2pkgd serve`, the image's `q2pkgd` service, makes each app it starts a runit service of its own, `/run/vamp/sv/<id>` (its `runsv` started by `q2pkgd`; `sv status /run/vamp/sv/<id>` from a shell), whose `run` is `q2pkgd app-run /mnt/mmc/.<id>`:

- **An API 1 app** runs as its user ([Users and groups](#users-and-groups)). A `service` is kept up (`runsv` starts it again when it ends); any other kind runs once, and its own exit stands.
- **An API 0 app** runs as today, as root with no user of its own: its `run` script, which starts the app's loop in the background, leaves the loop's pid in `/tmp/q2-<id>` and returns; `app-run` then watches that pid, so runit sees the app running while its loop lives, and a stop is a TERM to the loop, as today's Stop is. While the loop lives `app-run` keeps Wi-Fi up, as today's Smart Wi-Fi does for a card app running (`patch/addon.c` `addon_running`, [internals: Smart Wi-Fi](../internals.md#smart-wi-fi)): Q2NET/1 `wake` as it starts and every 60 s after, so the radio goes off 4 to 5 idle minutes after the app ends ([q2netd](../netd.md)); a card game, which today's does not count, sends none. ponytail: Auto Power Off's charge wait turns Wi-Fi off ([q2sysd](../sysd.md#auto-standby-and-auto-power-off)) and a running app's next `wake` brings it back, where today's Smart Wi-Fi wakes nothing while powering off (`smart_ready`); `q2sysd` telling `q2netd` of the charge wait, and `q2netd` holding the radio off through it, would lift it. Before each start `q2pkgd` writes `/tmp/q2-addon.caps`, the capability line an API 0 app reads once when it starts ([internals: Card apps](../internals.md)), with the words this image serves: `catalogue` (`q2libd` reads the app's `catalogue.tsv`, and `q2playd` hands it the Library's plays of its songs) `playlist` (`q2playd` plays the m3u its `.play` names), `ahead` (`q2playd` writes Download Ahead's `.ahead`, [q2playd: Download Ahead](../playd.md#download-ahead); the app's `.stream` is the UI's to show), and `ratings` and `likes` (`q2playd` appends the stars and likes to `ratings.out` and reads `ratings.in`, [q2playd: Ratings and likes](../playd.md#ratings-and-likes)), `sleep` (`q2playd` keeps the app's sleep timer, `/tmp/q2-<id>.sleep`, [q2playd: An app's sleep timer](../playd.md#an-apps-sleep-timer)), and `grow` (the app writes a song in place as it arrives, and `q2playd` queues it once its start is there, [q2playd: A song played while it arrives](../playd.md#a-song-played-while-it-arrives)), then the words of the UI `q2ui` draws, as its last `uicaps` gave them ([The UI's words](#the-uis-words)).

`q2playd` asks it to start a stopped app before a server play ([q2playd: Server songs](../playd.md#server-songs)); `q2ui` will ask it to open a foreground app (`front`, [The app in front](#the-app-in-front)) and to stop the streaming apps (`streaming stop`, Streaming > Configuration's Stop Streaming Services), will give it the words of the UI it draws (`uicaps`, [The UI's words](#the-uis-words)), and will follow the apps' states and the front with `watch` ([Watch](#watch)).

The socket is `/run/vamp/pkg.sock`, in [the common shape](README.md#the-common-shape), mode 0666: no permission guards the hello, and each command is checked against the caller's uid (`SO_PEERCRED`'s). Root, which the system's services are, may start, stop and ask about any app, and alone may send `streaming stop`, `front`, `uicaps` and `watch`; a package's own uid (from `/mnt/data/vamp/apps`) may ask its own `status` and `stop` itself; anything else is answered `err permission` and logged `refused uid N (app-x): start navi`.

| Command | Answer |
| --- | --- |
| `start ID [popup=P]` | `ok` once runit runs it, or when it runs already; `err app` (no `.<id>` on the card with a manifest this page accepts, or one with nothing to run: a theme, a language, an API 0 app with no `run`, a card game with no `q2-<id>`), `err not-added` (an API 1 app that `app-add` has not given a user, or one removed), `err start` (its `runsv` not up within 2 s). P is the theme's pop-up, percent-encoded, which a card game gets as `Q2_POPUP` ([Card games](#card-games)); `err popup` when it is empty or decodes to anything but letters, digits and spaces. `err audio` for a card game with the sound, not started yet. A service without `popup=` answers `err command`, so a UI may start the game again without it |
| `stop ID` | `ok` once it has ended, at most 5 s; `err stop` when it has not |
| `status ID` | `status ID running` or `status ID stopped` (an API 0 app also runs while the pid in `/tmp/q2-<id>` lives, however it was started); `err app` |
| `streaming stop` | Stop Streaming Services: every streaming app asked to stop at once, as `stop` asks one; `ok N` once all have ended, within 5 s in all, N the ones that were running; `err stop` when one has not. The streaming apps are every API 0 app but a card game, and every API 1 `browse` app. Today's (`stream_config.c` `sc_click`, `addon.c` `addon_stop`) TERMs each card app's loop through its `/tmp/q2-<id>`, on which the app saves its downloads or its queue; a card game has no such file there, so a game playing is left, and so is a background service (AirPlay, a scrobbler). The queue is not stopped here: today's page stops a streamed queue itself (`player_stop`), and on VampOS that is the UI's, over [Q2PLAY/1](playback.md) |
| `front ID [popup=P]` | ID in front ([below](#the-app-in-front)): `ok` once it runs, as `start` answers, and its errors; the app in front before it leaves the front first, stopped unless it may run in the background (`err stop` when it does not end within 5 s, and then none is in front). A refused ID (`err app`, `err not-added`, `err popup`) changes nothing |
| `front -` | None in front: the app in front leaves it as above; `ok`, or `err stop` |
| `front` | `front ID` while ID is in front and runs, else `front -` |
| `uicaps WORDS` | The capability words of the UI `q2ui` draws ([below](#the-uis-words)), kept in place of the last `uicaps`'s; `ok`, `err argument` (nothing kept), `err write` (kept, the caps file not written) |
| `uicaps` | None of the UI's words; `ok` |
| `watch` | `ok`; then `status ID running` and `status ID stopped` as an app starts, ends, is stopped or is lost (its loop or its `runsv` gone), and `front ID` and `front -` as the app in front changes ([below](#watch)) |
| `caps` | `caps start stop status streaming front uicaps watch` |

The examples' card: `.navi`, an API 0 app with a `catalogue=1` manifest and a `run` script as q2-subsonic's; `.radio`, the API 1 app [below](#examples), not added; `.dusk`, a theme.

```conformance
> Q2PKG/1
< Q2PKG/1 ok
> caps
< caps start stop status streaming front uicaps watch
> status navi
< status navi stopped
> start navi
< ok
> status navi
< status navi running
> start navi
< ok
> stop navi
< ok
> status navi
< status navi stopped
> start radio
< err not-added
> start dusk
< err app
> start nobody
< err app
> status ../navi
< err app
> launch navi
< err command
> start navi popup=modern%3Brm
< err popup
> stop navi popup=modern
< err command
```

### The app in front

The app whose pages or canvas are on the screen is the one in front, and `q2ui` says which (`front ID` as it opens one, `front -` as it goes back to its own pages). As an app leaves the front, `q2pkgd` stops it unless it may run in the background: an API 1 app with `background` among the permissions approved at `app-add` (every `service` has it), and an API 0 app but a card game, since today's card apps run on in the background until they end themselves or Stop Streaming Services ends them, and today's game runs only while it has the screen (Return held ends it). `start` puts nothing in front: it is a start in the background, as `q2playd`'s for a server play. Which app is in front is `q2pkgd`'s alone and in memory: a `q2pkgd` started again has none in front until `q2ui` says.

```conformance
> Q2PKG/1
< Q2PKG/1 ok
> streaming stop
< ok 0
> start navi
< ok
> streaming stop
< ok 1
> status navi
< status navi stopped
> front
< front -
> front navi
< ok
> front
< front navi
> front nobody
< err app
> front radio
< err not-added
> front
< front navi
> front -
< ok
> front
< front -
> status navi
< status navi running
> stop navi
< ok
> front navi extra
< err command
> front - popup=modern
< err command
```

### The UI's words

Today's Vamp writes one line of card-app words, `ADDON_CAPS` with Download Ahead's (`patch/addon.c`, [internals: Card apps](../internals.md#card-apps)). On VampOS some are the services' and the rest the UI's: `q2pkgd`'s own, above (`catalogue playlist ahead ratings likes grow sleep`), always come first, and `q2ui` gives the rest, the words of the pages and rows it draws for Q2SPOT/1 (today's `progress pages library goto sections art window urls sort field more fav now artist album playlists storage signin libsource radio status holdmenu clip`, and `game` once it draws a card game's canvas; not `audio`, which `start` refuses, [Card games](#card-games)), with `uicaps`. `q2pkgd` keeps them in memory, so a `q2pkgd` started again has none until `q2ui` sends them again, and writes the caps file at once when they change and at each API 0 start. Today's apps read the file once, as they start (q2-subsonic's `newDaemon`), so a change reaches a running app at its next start.

A `uicaps` line is checked whole before anything is kept: each word 1 to 16 bytes of `a-z`, `0-9` and `-`, one space between words, 40 words at most and the line 320 bytes at most (a line over 512 bytes ends the connection, as [the common shape](README.md#the-common-shape) has it). Anything else is `err argument`, and the words of the last good `uicaps` stay. A word `q2pkgd` serves itself, or one given before in the same line, is dropped, so a `uicaps` can add words but never remove or replace the services'.

```conformance
> Q2PKG/1
< Q2PKG/1 ok
> uicaps pages progress holdmenu
< ok
> uicaps pages playlist pages
< ok
> uicaps Pages
< err argument
> uicaps pages;rm
< err argument
> uicaps pages  progress
< err argument
> uicaps
< ok
> uicaps abcdefghijklmnopq
< err argument
```

The caps file after the first `uicaps` above:

```text
catalogue playlist ahead ratings likes grow sleep pages progress holdmenu
```

and after the second, `catalogue playlist ahead ratings likes grow sleep pages`; after the bare `uicaps`, the services' words alone.

### Watch

`watch` subscribes the connection: `ok`, then a line at each change, between the answers to its own commands. `status ID running` and `status ID stopped` follow an app's state as `status` reports it: started, ended by itself, stopped, or lost (an API 0 app's loop gone, or the `runsv` of a game or an API 1 app); `front ID` and `front -` follow `front`'s answer, so the app in front ending is `front -`. The apps followed are those with a `runsv` folder in `/run/vamp/sv` (every app `q2pkgd` has started since the Q2 booted) and the app in front; an API 0 loop started outside `q2pkgd` that it never started is not followed. `q2pkgd` looks after each command and every 250 ms while a connection watches. A card game in front that ends itself (its own Quit) is told as `status ID stopped` then `front -`, within 250 ms: `q2ui`'s word to take the screen back, with no `status` polled; `runsv` runs a game once, so it is not started again.

```text
> watch
< ok
> front fidget popup=modern%201c1c1c%203a3a3a%20ffffff%20aaaaaa%20ff8800%20ffffff
< ok
< status fidget running
< front fidget
  (the player picks Quit in the game; q2-fidget exits)
< status fidget stopped
< front -
```

ponytail: a run shorter than 250 ms between two looks, a `service` that `runsv` starts again at once after it ended, is told as nothing; `runsv`'s `supervise/stat` watched with inotify would catch it.

```conformance
> Q2PKG/1
< Q2PKG/1 ok
> watch
< ok
> start navi
< ok
< status navi running
> front navi
< ok
< front navi
> status navi
< status navi running
> stop navi
< ok
< status navi stopped
< front -
```

### Card games

An API 0 app whose `q2app` holds `game=1` (q2-fidget) has no `run`: it is the program `.<id>/q2-<id>`, which today's Vamp forks and runs over the whole screen while the UI forwards its input ([internals: Card apps](../internals.md#card-apps)). `start` runs that program once under its `runsv`, as root with no arguments, its own files but the standard three closed, and `Q2_POPUP` from `popup=` (`games.c` `popup_env`'s `modern` and six colours, [librespot: Game pop-ups](../librespot.md#game-pop-ups)); a start with no `popup=` leaves it unset, and the game keeps its own look. `stop` passes a TERM on, and a game still there 3 s later is KILLed, as today's Return held ends one (`GAME_KILL_MS`). Drawing over it and its input datagrams (`/tmp/q2-<id>.input.sock`) are `q2ui`'s ([roadmap: The API](../vamp-os.md#the-api), UI canvas).

ponytail: a card game with `audio=1` too (q2-groovebox) is refused with `err audio`. Today's opens the output itself, given the device as its argument once the player has let it go; here `q2playd` holds the output, and the hand-over (a hold on it with the queue put aside, the device named) is a design not made yet.

A start, as `q2ui` would send it, and the program's environment:

```text
> start fidget popup=modern%201c1c1c%203a3a3a%20ffffff%20aaaaaa%20ff8800%20ffffff
< ok
  (.fidget/q2-fidget runs with Q2_POPUP=modern 1c1c1c 3a3a3a ffffff aaaaaa ff8800 ffffff)
> stop fidget
< ok
```

```conformance
> Q2PKG/2
< err version
```

**Tests.** `python3 test/launch.py` (pytest): `q2pkgd serve` built for this machine, with BusyBox 1.37.0's own `runsv` (the image's, built for this machine from the same source) and a stand-in for q2-subsonic, replays these transcripts as root (`q2pkgd` in a user namespace where the suite's connections arrive as uid 0); checks the caps file's words, the API 0 loop ended by `stop` and by `sv down`, an API 1 app started through `app-run` as its user (here it cannot become that user, and runs nothing), a `service` started again by `runsv`; an API 0 app's Q2NET/1 `wake` to a stand-in `q2netd` as it starts and every `--wake-every` S while its loop lives, and none after `stop` or from a card game; a card game run from `q2-<id>` with no arguments and the pop-up as `Q2_POPUP` (unset with no `popup=`), stopped, one that ignores its TERM KILLed 3 s on, a `popup=` with a `;` and an empty one `err popup`, and one with the sound `err audio` with nothing run; a package's uid allowed only its own `status` and `stop`, and neither `streaming stop` nor `front`; `streaming stop` ending a running API 0 loop (`ok 1`) and one started outside `q2pkgd`, and leaving a card game playing and a service kept up by `runsv`; the app in front: a card game leaving the front ended and an API 0 app leaving it running on, `front`'s `popup=` reaching the game, a refused `front` changing nothing, an app stopped no longer in front and a `start` putting none there, and an API 1 app without `background` stopped as it leaves the front while one with it (a service) is kept up; the UI's words after the services' in the caps file as `uicaps` answers and in the line an API 0 app reads at its start, a service's word and a repeat dropped, a bare `uicaps` leaving the services' alone, the limits' edges taken (18 words of 16 bytes, 40 words), and a hostile line (a capital, a `;`, a `/`, an `=`, a byte over 0x7f, a tab, two spaces, a trailing space, a word of 17 bytes, 41 words, a line over 320 bytes) `err argument` with the last good words kept; `uicaps` and `watch` refused to a package's uid, with nothing written; and `watch`: a start, a front, a stop (the front with it), a game leaving the front and Stop Streaming Services told, a refused front and a `status` telling nothing, an API 0 loop ending itself and a game's `runsv` killed told as lost, a game in front ending itself told `status ID stopped` and `front -` with its `runsv` left wanting it down, each watcher told and a connection not watching told nothing; and `q2playd` and `q2pkgd` together: a server play of a stopped app starts it and plays the m3u it answers. Copies of `q2pkgd.c` without the caps line, letting any uid in, keeping every app up, not passing a TERM on to an API 0 loop, or taking an API 1 app for an API 0 one each fail it, as do copies that never KILL a game, drop its `Q2_POPUP`, let any byte into it, run a game's `run` instead of its binary, or start a game with the sound (`Q2PKGD_SOURCE`), and copies whose `streaming stop` stops a card game, stops a service, answers before the apps have ended, or counts none, that send no `wake`, send one only at the start or send one for a card game, and copies whose `front` keeps every app leaving it, stops every one, takes no API 1 app as a background one, lets a package's uid ask it, keeps a stopped app in front, or lets a refused one change the front, and copies whose `uicaps` lets any byte in, has no limit on a word's length, the words' count or the line's, keeps the words before a bad one, puts the UI's words in place of the services', keeps a repeat or a service's word, lets a package's uid send it, or writes the caps file only at a start, and whose `watch` lets a package's uid in, looks only after a command, tells no front, or tells every connection. The suite waits for `q2pkgd`'s answer to a hello before its first command, not for its socket's file: `bind` makes the file before `listen`, and a copy sleeping between the two failed the first command with `ConnectionRefusedError` while the suite waited for the file. An API 1 `browse` app's `streaming stop` is not seen here: such an app cannot run as its user on this machine, so the suite has none running to stop; copies of `q2playd.c` writing the catplay before the socket is there, not asking `q2pkgd`, or with no 15 s limit fail `test/playd.py`'s server songs and this suite's server play (`Q2PLAYD_SOURCE`). `test/os_image.py`'s boot starts and stops an API 0 stand-in over Q2PKG/1 under the image's own `runsv` and checks its caps line; `--perturb pkgd-off` fails it.

`app-run` makes itself the API 0 loop's subreaper (`PR_SET_CHILD_SUBREAPER`, Linux 3.4's), so the loop, orphaned when its `run` script returns, is its child to wait for. QEMU's user mode refuses that call (`EINVAL`, QEMU 8.2), so under the emulator the loop is watched by its pid every 500 ms and init reaps it; whether Shanling's 5.10 kernel takes it is a Q2 question ([vamp-os-base: Needs a device](../vamp-os-base.md#needs-a-device)).

## Examples

Each block below is checked by `test/apps.py`: its first line names the folder, `ok` or `refused`, and the files beside the manifest.

```q2app .radio ok q2-radio
name=Radio
api=1
version=1.2.0
kind=browse
entry=q2-radio --quiet
permissions=playback,network-hold
```

```q2app .scrobbler ok q2-scrobbler
name=Scrobbler
api=1
version=0.3
kind=service
entry=q2-scrobbler
permissions=playback,network-hold,background
```

```q2app .airplay ok q2-airplay
name=AirPlay
api=1
version=2.0
kind=service
entry=q2-airplay
permissions=playback,network-hold,background
```

```q2app .dusk ok
name=Dusk
api=1
version=1
kind=theme
```

```q2app .subsonic ok q2-subsonic run
name=Subsonic
catalogue=1
covers=1
```

```q2app .tetris refused q2-tetris
name=Tetris
api=1
version=2.0
kind=toolkit
entry=q2-tetris
permissions=screen
```
