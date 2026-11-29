# Q2SYS/1: the system

`q2sysd`'s socket, `/run/vamp/sys.sock` ([q2sysd](../sysd.md)), in [the common shape](README.md#the-common-shape): the screen, the battery, the USB mode, standby and the clock.

| Command | Answer |
| --- | --- |
| `screen` | `screen on` or `screen off` |
| `screen on`, `screen off`, `screen toggle` | `ok` |
| `awake` | `ok`: a use, as a key press is, so the screen's off time starts again ([q2sysd: The screen off time](../sysd.md#the-screen-off-time)); for an app that shows something with no key pressed (a video, a game); capability word `awake` |
| `brightness P` | `ok` for 0 to 100 percent, else `err brightness` |
| `hold drop` | `ok`, or `err hold` with no power key press down: the Centre press down now is the UI's (Buttons Lock's card took it as its wake), so holding it powers nothing off and restarts nothing in the charge wait, as today's Vamp's `keylock_gate` drops that press's long press ([internals: Buttons lock](../internals.md#buttons-lock)). That press only: its release ends it, and the next press is timed afresh whoever sent the word, so a UI that dies leaves the hold working. Sent as the UI reads the press: `q2sysd` reads its own input first, so a press the UI has seen is there; one already released is `err hold`, and no drop is kept for a press to come ([q2sysd: What it does](../sysd.md#what-it-does)); capability word `hold` |
| `battery` | `battery level=PERCENT mv=MILLIVOLTS status=TEXT cable=0\|1`; `status` is the kernel's text, percent-encoded (`Not%20charging`) |
| `battery history` | `row at=SECONDS level=PERCENT` a line, the oldest first, then `ok`: Battery History, the level's falls since the cable was last out, today's Vamp's record on the card ([q2sysd: Battery History](../sysd.md#battery-history)). `at` is seconds since 1970 (UTC); one under 1600000000 (2020-09-13) was stamped by a clock never set, so the page shows the time since the first row instead, as today's does. No rows yet (a cable in since the boot, or nothing read): `ok` alone; capability word `battery-history` |
| `usb` | `usb adb`, `usb storage`, `usb dac` or `usb car` |
| `usb adb`, `usb storage` | `ok`, or `err usb` (a card that is busy is not shared) |
| `usb dac` | `ok`, or `err usb`: the Q2 a USB DAC for the computer, the player stopped ([dacloop](../dacloop.md)); capability word `usb-dac` |
| `usb car` | `ok`, or `err usb`: Car Audio, the Q2 shown to the host as an iPhone until q2-iap decides; a car stays (a `car` event), anything else ends in `usb adb` ([Car Audio on VampOS](../car-audio-os.md)); capability word `usb-car`. q2sysd also changes the mode itself at a cable in and out ([q2sysd: The cable](../sysd.md#the-cable)), each change told as below |
| `standby` | `ok`, before the Q2 suspends |
| `power off` | `ok`, then General's Shut Down: with no cable the Q2 powers off as the power key's hold does it (`power off` told); with a cable in, the charge wait (`charge wait` told), as today's Shut Down row opens stock's power-off page ([q2sysd: Restart and Shut Down](../sysd.md#restart-and-shut-down)); again while it waits, `ok` alone. Capability word `power-off`, so a UI sends it only to a `q2sysd` that has it |
| `reboot` | `ok`, then General's Restart: the Q2 restarts, cable or none (`reboot` told); from a card boot it comes back in today's Vamp. Capability word `reboot` |
| `sleep` | `sleep left=SECONDS` (rounded up) or `sleep off`: the Sleep Timer, stock's timed power off ([q2sysd: The Sleep Timer](../sysd.md#the-sleep-timer)); capability word `sleep` |
| `sleep SECONDS`, `sleep off` | `ok`, or `err sleep` for a time that is not a whole number of minutes from 60 to 86340 (stock's 0:01 to 23:59, digits only): the timer set, a new time replacing the one running, or ended. At zero the Q2 powers off whatever plays (with a cable in, the charge wait of Auto Power Off). Kept in RAM, as stock keeps it: a restart forgets it |
| `heat` | `heat STATE`: the overheat guardian's state, `pending`, `ok`, `nosensor`, `warn`, `loadwarn`, `poweroff-hot` or `poweroff-load`, or `off` where it does not run (a card boot: today's Vamp's own guards) ([q2sysd: Heat](../sysd.md#heat)); capability word `heat` |
| `jack` | `jack po=P bal=B`: the 3.5 mm (`po`) and 4.4 mm (`bal`) jacks, 1 plugged, 0 not, -1 not read yet ([q2sysd: The jacks](../sysd.md#the-jacks)); capability word `jack` |
| `time` | `time zone=NAME`: the zone in effect, the zoneinfo name config.ini's `[SYSSET] TIMEZONE` gives, or `none` ([q2sysd: The clock](../sysd.md#the-clock)); capability word `time` |
| `time set SECONDS` | `ok`, or `err time`: the system clock set to SECONDS since 1970 (UTC), then the RTC written, as stock's Set Time does |
| `time save` | `ok`, or `err time`: the system clock written to the RTC (UTC), as stock does after a network sync (`q2netd`'s) |
| `find` | `ok`, or `err find` with no buzzer driver: Find My Vamp's jingle on the internal buzzer, the screen lit, until any key, the wheel or a touch, `find stop` or a minute; again while it plays, its minute starts again ([q2sysd: Find My Vamp](../sysd.md#find-my-vamp)) |
| `find stop` | `ok`: the jingle stopped |
| `click` | `ok`: one click of the internal buzzer, Key Tone's ([q2sysd: Key Tone](../sysd.md#key-tone)); `err click` while one sounds, while Find My Vamp's jingle plays, or with no buzzer driver |
| `find state` | `find 1` while it plays, else `find 0` |
| `about` | `about product=Vamp version=TEXT firmware=TEXT commit=TEXT card_total=BYTES card_free=BYTES data_total=BYTES data_free=BYTES serial=TEXT`: General > About's system values, the image's release (`version` this build's, a beta's with its number; `firmware` the stock version its vendor set is checked against; `commit` the tree it was built from; `none` where the image does not say) the room on the card and on `/mnt/data` (0 and 0 for a card not mounted), and stock's Serial Number from the `userid` partition (`none` where it cannot be read) ([q2sysd: About](../sysd.md#about)); capability word `about` |
| `reset settings`, `reset database`, `reset all` | `ok`, then the Q2 restarts: General > Reset Settings' Reset Settings Only, Reset Database and Full Factory Reset, today's (stock's) files removed once the services have stopped ([q2sysd: Reset](../sysd.md#reset)); another word `err reset`; capability word `reset`; `err reset card` and nothing removed while VampOS runs from the card, whose `/mnt/data` is the installed system's ([q2sysd: Reset](../sysd.md#reset)) |
| `heat cancel` | `ok`: the load warning's Cancel, for a UI that does not serve Q2UI/1's `ask` |
| `watch` | `ok`; then `screen on`, `screen off`, `battery ...`, `charge held level=N`, `charge allowed level=N`, `history at=SECONDS level=PERCENT rows=N` (a row of Battery History, `rows=1` a new history begun), `charge held dac` and `charge allowed dac` (USB DAC Charging off holding the charger while the Q2 is a USB DAC), `carmode off left=10` and `carmode cancelled` (In-Vehicle Mode: the car's power gone, the power off in 10 s unless it comes back: [q2sysd: In-Vehicle Mode](../sysd.md#in-vehicle-mode)), `usb adb`, `usb storage`, `usb dac`, `usb car`, `car`, `usb ask` (a cable in on Ask Every Time: the chooser's to draw), `standby`, `resumed`, `sleep left=S` and `sleep off` (the Sleep Timer set or ended) and `sleep end` (it ran out: the power off or the charge wait next), `charge wait` (Auto Power Off or the Sleep Timer ending with a cable in: the Q2 stays on until the cable is out or the battery is full, [q2sysd](../sysd.md#auto-standby-and-auto-power-off); the charge screen is the UI's to draw), `jack po 1`, `jack po 0`, `jack bal 1`, `jack bal 0` (a plug, an unplug that lasted), `heat warn`, `heat nosensor`, `heat ok`, `heat loadwarn left=S`, `heat cancelled`, `heat off` (the guardian's events: the music paused, the power off 10 s later), `time zone=NAME` (the zone changed) and `time set` (the clock set by hand), `lowbattery warn` (under 16%, once a discharge) and `lowbattery off` (the power off that follows five low readings: [q2sysd: A low battery](../sysd.md#a-low-battery)), `find on` and `find off` (the jingle starting and ending), `reset KIND` (a reset asked for, the restart next), `power off` and `reboot` lines as they happen |
| `caps` | `caps screen awake brightness usb usb-dac usb-car standby power-off reboot sleep heat jack battery battery-history time find click hold about reset watch` |

```conformance
> Q2SYS/1
< Q2SYS/1 ok
> caps
< caps screen awake brightness usb usb-dac usb-car standby power-off reboot sleep heat jack battery battery-history time find click hold about reset watch
> screen
< screen on
> find state
< find 0
> find stop
< ok
> click
< ~ ok|err click
> awake
< ok
> hold drop
< err hold
> screen off
< ok
> screen
< screen off
> screen toggle
< ok
> screen on
< ok
> brightness 50
< ok
> brightness 101
< err brightness
> battery
< battery level=73 mv=3912 status=Discharging cable=0
> battery history
< ~ row at=[0-9]+ level=73
< ok
> usb
< usb adb
> usb adb
< ok
> usb dac
< ~ ok|err usb
> usb adb
< ok
> usb car
< ~ ok|err usb
> usb adb
< ok
> heat
< ~ heat (pending|ok|nosensor|off)
> jack
< ~ jack po=-?[01] bal=-?[01]
> heat cancel
< ok
> time
< ~ time zone=[A-Za-z0-9_+/-]+
> time save
< ~ ok|err time
> time set 1767225600
<* ~ time set
< ~ ok|err time
> time set 12x
< err time
> about
< ~ about product=Vamp version=\S+ firmware=\S+ commit=\S+ card_total=\d+ card_free=\d+ data_total=\d+ data_free=\d+ serial=\S+
> reset nothing
< err reset
> sleep
< sleep off
> sleep 59
< err sleep
> sleep 3600
< ok
> sleep
< ~ sleep left=(3600|3599)
> sleep off
< ok
> sleep
< sleep off
> watch
< ok
> standby
<* ~ standby|screen off
< ok
```

```conformance
> Q2SYS/2
< err version
```

Restart and Shut Down, fenced `conformance not-replayed`: each would end the service under test, so the replay skips them, and `test/sysd.py` runs them against stand-in commands. `test/conformance.py` `NOT_REPLAYED` names these two, and `test/unit/test_docs.py` fails a held block for any other command.

```conformance not-replayed
> Q2SYS/1
< Q2SYS/1 ok
> power off
< ok
```

then, with a cable in, the watcher's `charge wait` until the cable is out or the battery is full, and `power off`.

```conformance not-replayed
> Q2SYS/1
< Q2SYS/1 ok
> reboot
< ok
```
