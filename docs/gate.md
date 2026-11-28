# q2gate

`q2ui` (this tree's `ui/`) talks to `demo` on today's Vamp: it writes settings and verbs down a pipe it is handed (`--ctl FD`, `patch/q2ui_gate.c` on `feat/render-engine`), and reads what `demo` says in three files. With no `demo`, `q2gate` (`gate/q2gate.c`) is that other end, so the UI's status row, Control Center, Wi-Fi page and Bluetooth page work on VampOS until `q2ui` speaks Vamp API 1 itself ([ui-rewrite: The seams](ui-rewrite.md) on `feat/render-engine`).

| What | Where |
| --- | --- |
| Source | `gate/q2gate.c`, `gate/Makefile` |
| In the image | `/usr/bin/q2gate`, the `q2gate` service (`os/package/q2gate`, `/etc/sv/q2gate`) |
| The pipe | `/run/vamp/ui.ctl`, a FIFO: the `q2ui` service opens it both ways on fd 3 and passes `--ctl 3`; `q2gate` opens it both ways too, so neither waits for the other and neither sees an end when the other restarts |
| Tests | `test/gate.py` (this machine, stand-ins for the four services) |

## The pipe

A line each, at most 80 bytes with its `\n` (a longer one is dropped), as `q2ui_gate.c`'s `ctl` reads them:

| Line | Vamp API 1 |
| --- | --- |
| `set wifi 0\|1` | Q2NET/1 `off` or `wake` |
| `set bt 0\|1` | Q2BT/1 `power off` or `power on` |
| `set smart 0\|1` | `[Q2POD] SMARTWIFI` and Q2NET/1 `smart off\|on` |
| `set eq 0\|1` | Q2PLAY/1 `eq off` or `eq on` ([q2playd: The EQ switch](playd.md#the-eq-switch)) |
| `set car 0\|1` | `[Q2POD] CARREMOTE`, which `q2carrd` follows |
| `set bright N` (0 to 100) | Q2SYS/1 `brightness N` and `[SYSSET] LIGHTNESS` |
| `set gapless`, `xfade` | `[PLAYSET] GAPLESS`, `[Q2POD] XFADE`, which `q2playd` reads again |
| `set chargelimit 0\|1`, `standby 0\|1`, `autooff` (0 to 4), `carmode 0\|1`, `standbylimit` (0 to 3), `dacharge 0\|1` | Settings > Battery's (today's Power page): `[Q2POD] CHARGELIMIT`, stock's `[SYSSET] STANDBYMODE` (Auto Standby) and `SAVEPOWERMODE` (Auto Power Off), `[Q2POD] STANDBYLIMIT` ([sysd: Standby Limit](sysd.md#standby-limit)), In-Vehicle Mode's `[SYSSET] CARMODE` ([sysd: In-Vehicle Mode](sysd.md#in-vehicle-mode); `q2playd` reads it for its kept queue too, [playd](playd.md#memory-playback)) and USB DAC Charging's `[PLAYSET] USBDAC_CHARGE` with `[Q2POD] DACCHARGEOWN` 1 written first ([sysd: USB DAC Charging](sysd.md#usb-dac-charging)), all of which `q2sysd` reads again within a second |
| `set light` (0 to 2), `motion`, `home` (0, 1), `songartist` (0 to 3), `songlength` (0 to 2), `night` (0 to 2), `nightk` (2000 to 5000 in hundreds) | `[IPOD] LIGHT`, `REDUCEMOTION`, `HOME`, `SONGARTIST`, `SONGLENGTH`, `[Q2POD] NIGHTSHIFT`, `NIGHTK`: `q2ui` reads its own settings back from `config.ini` |
| `set wake 0\|1`, `lock 0\|1`, `clicker` (0 to 3), `wheel` (10 to 200 in tens) | Settings > Controls': `[Q2POD] WAKEDOUBLE`, which `q2sysd` (Centre's wake: [sysd](sysd.md#what-it-does)) and `q2ui` (the other keys', `ui/sidekeys.c` `side_wakes`) read again; Buttons Lock as today's `lock_set` saves it, `[SYSSET] LOCKMODE` 2 then `LOCKFLAG`, which `q2ui`'s `sidekeys.c` honours at each dark press; the Clicker's row as `clicker.c` `clicker_step` saves it, 0 Off (`[SYSSET] KEYTONE` 0, `[IPOD] CLICKER` left), 1 Speaker, 2 Headphones and 3 Both (`KEYTONE` 1 with `CLICKER` 1, 2 and 0), read at each click ([Key Tone](#key-tone)); `[Q2POD] WHEELSENSITIVITY`, for whoever reads the wheel: `q2ui` (`ui/input.c`), which does not read it yet |
| `set lighttime` (0 to 5), `keeplit`, `accent` (10, 11), `battery`, `nptime`, `covermode`, `biglib`, `cfposition` (0, 1) | Settings > Display's other rows (`ringnav_display`): stock's Screen Off Time, `[SYSSET] LIGHTTIME`, its page's six rows (`systemset_lighttime_page_init`), which `q2sysd` reads again within a second ([sysd: The screen off time](sysd.md#the-screen-off-time)); Smart Awake `[IPOD] KEEPLIT`; Appearance's Accent `[IPOD] OLED_ACCENT`, the theme's two (`assets/themes/oled/theme.xml`: after the ACCENTS rows, Blue 10 and Arterial 11), Battery `[IPOD] BATTERY` (the theme's icon 0 and percent 1) and Track Time `[IPOD] NPTIME`; stock's Enlarged Album Art `[PLAYSET] COVERMODE`; Cover Flow's Fast Navigation and Position, `[Q2POD] BIGLIBRARY` and `CFPOSITION`. `q2ui` reads its own settings back from `config.ini`, and Smart Awake's `awake` on Now Playing is `q2ui`'s to send ([sysd](sysd.md#the-screen-off-time)) |
| `set autotime`, `clock24`, `autozone` (0, 1), `timezone` (an index into the image's zone table) | General > Date & Time: stock's Set Time Automatically `[SYSSET] AUTOSYNCTIME` (`q2netd`'s, [netd: Network time](netd.md#network-time)), 24-Hour Time `[SYSSET] TIME24H`, Time Zone `[SYSSET] TIMEZONE`, the zone page's index, refused past the lines of `/usr/share/vamp/timezones` (`q2sysd`'s, [sysd: The clock](sysd.md#the-clock)); today's Automatic Time Zone `[Q2POD] AUTOZONE`, which a zone picked by hand writes 0 first, as `autozone_off` does. ponytail: nothing on VampOS looks the zone up (today's `patch/autozone.c` asks a server online after a Wi-Fi join), so the switch is kept and honoured by none; a lookup in `q2netd` that writes `TIMEZONE` would lift it |
| `set dlna` (0, 1) | General > Network's DLNA, stock's `[SYSSET] DLNA`, which `q2dlnad` reads every 5 s ([dlnad: On and off](dlnad.md#on-and-off)) |
| `localsend 1`, `localsend 0` | General > Network's Wi-Fi Transfer, today's LocalSend page, which starts `q2send` while it is open: `sv up` or `sv down` of `/etc/sv/q2sendd` as the page opens and closes ([services: LocalSend](vamp-os-services.md#localsend)) |
| `set ahead` (0 to 3) | Streaming > Configuration's Download Ahead, `[Q2POD] AHEAD`, which `q2playd` reads again ([playd: Download Ahead](playd.md#download-ahead)) |
| `streamhide KEY 0\|1` | Show in Streaming: KEY (letters, digits, `.`, `_`, `-`: a fixed row's `TIDAL`, `SPOTIFY`, `DOWNLOADS`, `RADIO`, `AIRPLAY` or a card app's id) taken out of (0) or added to (1) `[Q2POD] STREAMHIDE`'s comma list as today's `stream_config.c` `svc_toggle` does, within its 200 bytes; `q2ui`'s Streaming list reads it back |
| `scan` | Q2NET/1 `scan` (on a thread of its own: it waits for the radio) |
| `join NAME` | a saved network is `q2netd`'s to join; an open one heard is saved (`add`); then `wake`. A secured network not saved needs its password typed, on a page VampOS has not got (`demo`'s `kbwifipass_dialog`): it reads `Couldn't connect` |
| `btscan` | Q2BT/1 `scan` (60 s of discovery) |
| `btlink MAC` | as the row's click: the connected one `disconnect`ed, a paired one `connect`ed, a found one `pair`ed |
| `btforget MAC` | Q2BT/1 `forget` |
| `screenoff`, `wake` | Q2SYS/1 `screen off`, `screen on` |
| `carpair`, `carpairend` | Settings > Car Remote's Pair a Phone opened and closed: a code in `/tmp/coda-rc.qr` for the daemon's next pairing, made again while the page is up whenever a pairing spends it, and removed at the close ([Car Remote](#car-remote)) |
| `carforget ID`, `carrename ID NAME` | a paired phone (ID its 16 hex digits) taken out of, or renamed in, coda-rc's peers file ([Car Remote](#car-remote)); NAME's `\` and newline as `\\` and `\n`, at most 31 bytes |

A value out of its setting's range is refused (logged); a setting is written by changing its one line in `config.ini` (added to its section, or a new section at the end), the file written beside and renamed, under the lock `q2btd` and `q2playd` take for their own keys too (`ini/q2ini.h`, [vamp-os: User data](vamp-os.md#user-data)).

## The files

Asked of the services once a second and after each line, each written whole beside itself and renamed, only when it changes. the image's `q2ui` (its `ui/`, from the commit the image is built from) reads `.wifi` and `.bt`; it composes the status row's states from the services itself on VampOS (its `ui/api.c`, `--api auto` with `/run/vamp` there), and reads `/tmp/q2ui.status` only when it speaks to demo (`--api demo`, today's Vamp), so on VampOS that file is for a reader that wants the states in one place:

- **`/tmp/q2ui.status`**, `status_row.c` `status_row_state` then `control_center.c` `q2ui_cc_state`, in their order: `out` (`wire` when a jack is plugged and the music goes to the DAC, else `other`), `bt` as `status_row.c` `bt_slot` names it (`none` with Bluetooth off, on and idle, or the music on the wire; `connecting`; `rune` a connected headset; `car`), `btbatt` (-1: demo tells no headset battery), `relay`, `lock`, `sync`, `syncpm`, `offline` (none of those on VampOS yet: `none` or 0), `net` (1), `clock24` (`[SYSSET] TIME24H`, 1 when absent); then `wifi` (the radio not off), `bton`, `btbusy` (0), `airplay` (0), `car`, `smart`, `eq` (Q2PLAY/1 `eq`'s `on`: 1 while the 3EQ or the PEQ plays, as `g_equalizer_flag`), `usb` (`[Q2POD] USBPICK`'s name: Automatic, Charge Only, Transfer Files, USB Audio, USB Debugging, Ask Every Time), `cable` (Q2SYS/1 `battery`'s), `bright` (`[SYSSET] LIGHTNESS`, 50 when absent), `vol` (Q2PLAY/1 `now`'s) and `volmax` (`[PLAYSET] MAXVOLUME`). No `tz`: the zone is the system's (`/etc/localtime`, [sysd: The clock](sysd.md#the-clock)).
- **`/tmp/q2ui.wifi`**, `wifi_flows.c` `wifi_flows_networks`: `scan 1` while a search runs, else `scan 0`; then, with Wi-Fi on, `LEVEL LOCK STATE NAME` a network the last search heard, the ones joining, joined or failed first; LEVEL 1 to 4 by stock's steps (-65, -75, -80 dBm), STATE 0, 1 Connecting, 2 Connected, 3 Couldn't connect (30 s after a join that did not connect); a name's `\` and newline as `\\` and `\n`.
- **`/tmp/q2ui.bt`**, `bt_ui.c` `bt_q2ui_devices`: `scan 1` while a scan runs, else `scan 0`; then, with Bluetooth on, `PAIRED STATE MAC NAME` a device Q2BT/1 `devices` lists, the paired first; STATE 2 connected, else 0.

## Car Remote

Settings > Car Remote ([carrd](carrd.md), today's `patch/carremote_page.c`) shows what coda-rc's files say, as the payload's page reads them: the peers file (`/mnt/data/coda-rc/peers`, a phone's id, key, name and when it paired, 76 bytes a phone), `/tmp/coda-rc.online` (the phones connected and by which link), the seen file (`/mnt/data/coda-rc/seen`, when each was last connected), `/tmp/coda-rc.ble` (while a Bluetooth scan finds the Q2), `/tmp/coda-rc.iroh` (q2-iroh's endpoint id and relay, for Pair a Phone's QR code) and `/tmp/coda-rc.qr` (the code Pair a Phone shows). Each tick `q2gate` writes **`/tmp/q2ui.car`** from them, without the keys:

```
on 1                 the switch, [Q2POD] CARREMOTE (set car 0|1)
ble 1                a phone's Bluetooth scan finds the Q2 now
code 234567          the pairing code while Pair a Phone is up, else -
iroh F...F           q2-iroh's endpoint id (64 hex digits), else -
relay https://...    its home relay, else -
addr 10.0.0.5        the Wi-Fi address (Q2NET/1 status's ip), else -
0102030405060708 1 1 1700000000 0 Pixel
```

then a line a paired phone in the peers file's order: its id, connected (1) or not, the link (0 Wi-Fi, 1 Bluetooth), when it paired and when it was last connected (seconds since 1970, 0 unknown), and its name, escaped as the lists' are. The QR code's text is the page's to compose (`Q2MUSE:1:CODE:IROH:ADDR:RELAY` in capitals, `cr_qr_text`), and so is the choice between the QR code, the code alone and the steps to make the Q2 reachable (`cr_howto_mode`). Rename and Forget rewrite the peers file whole (beside itself, synced, renamed, mode 0600 as the keys are), as the payload's `cr_rewrite` does; the daemon follows a change within a second (`peers_poll`), closing a forgotten phone's sessions. The code is drawn as the page draws it: six digits from `/dev/urandom`, a draw past the last whole million taken again.

## Key Tone

`click 0` (a wheel's) and `click 1` (a press's) take the Clicker's route, as `clicker.c` `clicker_route` does: with `[SYSSET] KEYTONE` not 1, nothing (stock's own default is not read: a file without the key is silent); with `[IPOD] CLICKER` 0 Both (the default), the click mixed into what the player plays (Q2PLAY/1 `click wheel|button`) and the buzzer (Q2SYS/1 `click`); 1 Speaker, the buzzer alone and only while nothing listens (no jack plugged and the music on the DAC, as of the last tick); 2 Headphones, the player's alone. The dark screen's one click a pass and the row latch are `q2ui`'s.

## Not here yet

- General > Network's AirPlay switch: the AirPlay receiver is not in VampOS's scope ([roadmap: Scope](vamp-os.md#scope)), so its row has no word.
- A password typed for a new secured network, `relay` (Guest Play), `sync` (a card app's sync), `offline` (a server out of reach) and `net` (whether the internet answers).
- `q2ui` writes the pipe blocking: with `q2gate` down for good, a UI that keeps writing would fill the pipe (64 KB, some 800 lines) and wait. `runsv` starts `q2gate` again at once.

## Tests

`python3 test/gate.py` (pytest) builds `q2gate` for this machine and runs it under a temporary root with stand-ins for Q2SYS/1, Q2NET/1, Q2BT/1 and Q2PLAY/1 that answer each command and keep it: the status file byte for byte, a jack on Bluetooth reading `other` and a car the `car` slot, Bluetooth off `none`; every `set` sent or written (its section, a section added, `set eq` as Q2PLAY/1 `eq on`) and a value out of range refused; the Battery page's six (USB DAC Charging with its mark) and the Controls page's four in their sections (Buttons Lock's mode with its flag, On and Off; the Clicker's Off leaving the output, Both its 0) and their out-of-range values refused; a setting waiting while the test holds `config.ini.lock`, then keeping the holder's key; the `eq` slot from Q2PLAY/1 `eq` and `set eq 0` sent as `eq off`; a search's networks with stock's levels, the joined one first; a join saving an open network and following it to Connected; a secured one not saved reading Couldn't connect with nothing added; the devices paired first and `btlink`'s three ways with `btforget`; the screen's two words and a line too long dropped; each Clicker route, Key Tone off and a press's click; Car Remote's file from stand-in peers, online, seen, Bluetooth and q2-iroh files with no key in it, Pair a Phone's code drawn from a stand-in `/dev/urandom` (a draw past the last million taken again), made again once spent and removed at the close, and Rename and Forget rewriting the peers file at mode 0600 with an unknown id refused (copies that put a key in the file, write the peers file 0644, make no code once one is spent, take no second draw, or read no seen time each fail it); Streaming's Download Ahead and Show in Streaming (keys added and taken out in order, a value out of range or a key with a comma refused, the list's 200 bytes kept; copies without the room check or that keep a key taken out each fail it); Display's other eight rows in their sections with their out-of-range values refused (Screen Off Time 6, an accent the theme does not offer, read from its `theme.xml`), Date & Time's four (a zone picked by hand turning Automatic Time Zone off; the zone table's last index taken and one past it refused, the image's own table from `tools/vampos.py zones`), DLNA's switch, and `localsend`'s `sv up` and `sv down` through a stand-in `--sv` (copies that leave Automatic Time Zone on at a zone picked, take Screen Off Time 6, swap `up` and `down`, take accent 9, write DLNA in `[Q2POD]` or take an index one past the table each fail them); and the race a link's thread had with the main thread's tick: built with `ASK_HOOK` (300 ms between naming a service's socket and connecting), two `btlink`s with a tick every 100 ms meanwhile `connect` and `disconnect`, where `eb0eae6a`'s `ask`, which named the socket in one of `path()`'s four shared buffers, read the devices from a file's name and `pair`ed a paired device (red five times in five there, green five in five here). Copies of `q2gate.c` without the escape, with other levels, the paired not first, `btlink` never disconnecting, no `add`, an `add` for a secured network, `wire` on any output, the brightness not saved, no range check, no Connected, the clock's form fixed, the screen's words swapped, a key read from any section, `eq` fixed at 0, `set eq` dropped, Wheel Sensitivity off the tens, or Buttons Lock without its mode each fail it (`Q2GATE_SOURCE`).
