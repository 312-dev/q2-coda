# Q2BT/1: Bluetooth

`q2btd`'s socket, `/run/vamp/bt.sock` ([q2btd](../btd.md)), in [the common shape](README.md#the-common-shape): the radio, scanning, pairing, the paired devices, the connected headset's codec and battery. Where the music goes follows from it: while a headset's A2DP stream is up `q2btd` asks `q2playd` for `output bluetooth` ([Q2PLAY/1](playback.md)), and when it goes, `output dac`. Addresses are `AA:BB:CC:DD:EE:FF`; names are percent-encoded.

| Command | Answer |
| --- | --- |
| `status` | `status power=0\|1 state=absent\|off\|on\|scanning\|connecting\|connected device=ADDR name=... kind=KIND codec=CODEC rate=HZ kbps=N battery=PERCENT output=dac\|bluetooth relay=0\|1 alias=...`; `rate` is the stream's sample rate and `kbps` its bit rate where it is known (aptX and aptX HD, by the rate's family, as today's device page shows it), else 0 (SBC, AAC, LDAC); `device`, `name`, `kind` and `codec` are empty, `rate` and `kbps` 0 and `battery` -1 with no headset connected, `battery` -1 too while the headset has sent none. `absent` is no adapter (the radio not attached). `alias` is the adapter's Bluetooth name as phones see it (BlueZ's `Adapter1.Alias`), there with the radio off too, empty with no adapter; a rename is a `status` line to watchers. `relay` is Relay to Computer, on or off |
| `power on`, `power off` | `ok` once BlueZ has it, `err power`, `err no adapter`; the choice is kept across boots |
| `scan` | `ok` once discovery runs, `err power` with the radio off: 60 s of discovery, the Q2 discoverable for as long; each device heard is a `found` line to watchers |
| `devices` | a `device addr=ADDR name=... kind=KIND paired=0\|1 connected=0\|1 battery=PERCENT limit=N curve=even\|gentle` line for each device BlueZ knows (the paired ones, and those a scan heard), and `ok`. `limit` is the device's Volume Limit, 0 to 100 on the Q2's volume scale, 100 No Limit; `curve` its Volume Curve |
| `pair ADDR` | `ok` once paired (trusted, then connected to), `err pair`, `err no such device`, `err busy` (another pairing runs) |
| `connect ADDR` | `ok` once connected, `err connect`, `err not paired`, `err no such device` |
| `disconnect`, `disconnect ADDR` | `ok`, `err not connected`, `err disconnect`. A disconnect asked for is not reconnected |
| `forget ADDR` | `ok`, `err forget`, `err no such device`: the pairing removed, and with it the device's Volume Limit and Curve |
| `codec` | `codec name=CODEC rate=HZ available=CODEC,CODEC,... choice=auto\|CODEC` |
| `codec CODEC`, `codec auto` | `ok`, or `err codec` for one the headset does not offer; kept, and asked for at each connection of a headset that offers it. `auto` is bluealsa's own choice |
| `alias NAME` | `ok` once BlueZ has it, `err name` for a name today's Vamp would not take (1 to 30 printable ASCII characters, no `"`, `'`, `\` or `` ` ``, no space first or last), `err alias` when BlueZ refuses it. The Q2's Bluetooth name, phones' and cars' name for it: `Adapter1.Alias`, and `[Q2POD] BTNAME` in `config.ini`, today's Vamp's record of it, so both firmwares give the same name ([q2btd: The Bluetooth name](../btd.md#the-bluetooth-name)). `Vamp`, the default, is saved as none. Its `status` line to watchers carries the new `alias=` |
| `rename ADDR NAME` | `ok` once BlueZ has it, `err name` (the same rule), `err no such device`, `err rename`: the device's own name on the Q2 (`Device1.Alias`, which BlueZ keeps). A watcher gets its `device` line again, and the `status` line while it is the one connected |
| `limit ADDR N` | `ok`, `err limit` (N not 0 to 100, or the file not written), `err no such device`: the device's Volume Limit, the top of the Q2's volume while it is the Bluetooth output, 100 No Limit. Kept in today's Vamp's `/mnt/data/q2-btvollimit`, as today's device page keeps it ([q2btd: Volume Limit and Volume Curve](../btd.md#volume-limit-and-volume-curve)); while the device is the output `q2playd` is told at once and pulls the volume down to it. A watcher gets its `device` line |
| `curve ADDR even\|gentle` | `ok`, `err curve`, `err no such device`: the device's Volume Curve, how the Q2's 0 to 100 maps onto a headset's own level, in the same file; a connected headset's level is written on the new curve at once. A watcher gets its `device` line |
| `relay on`, `relay off` | `ok`, `err relay` when `config.ini` cannot be written. Relay to Computer: on, `bluealsa` offers the A2DP source role alone, so a computer pairs with the Q2 as a source to listen to, and the device paged at the start stays the one it was when the relay came on ([q2btd: Relay to Computer](../btd.md#relay-to-computer)). Kept as `[Q2POD] BTRELAY` in `config.ini`, today's Vamp's switch; a change restarts `bluealsa`, which drops the audio of a headset connected meanwhile |
| `watch` | `ok`; then `status ...` lines as they change, `device ...` lines (as `devices` gives them) for a paired device whose line changes (a rename, a connection, its battery), `found addr=ADDR name=... kind=KIND` for a device a scan hears, `pair-request addr=ADDR passkey=NNNNNN answer=yes\|no\|cancelled` for each pairing question answered (`cancelled`: BlueZ gave up on it) |
| `caps` | `caps status power scan devices pair connect disconnect forget codec alias rename relay limit curve watch` |

**`kind`**, from the device's Class of Device: `headphones`, `headset`, `speaker`, `car`, `audio` (another audio device), `phone`, `computer`, `other`. **Codecs** are bluealsa's names: `SBC`, `aptX`, `aptX-HD`, `LDAC` (and `AAC` in an image built with it, [vamp-os-base: Bluetooth](../vamp-os-base.md#bluetooth)).

**Pairing questions.** A numeric comparison is asked of the owner on `q2ui`'s pairing card through [Q2UI/1](notices.md) and only its Pair is a yes ([q2btd: The pairing card](../btd.md#the-pairing-card)); with no Q2UI/1, and for the other questions, the agent says yes to the device `pair` names, and to a device pairing with the Q2 during a `scan`'s 60 s, and no to any other ([q2btd: The agent](../btd.md#the-agent)). The `pair-request` line says what was answered.

The transcripts' stand-in (`test/btd.py`): an adapter named `Vamp`, a pair of headphones, `Fixture Buds` (`AA:BB:CC:DD:EE:01`, paired, the last device, battery 80 %, offering SBC, aptX and LDAC), connected by the auto-reconnect before the first line, and a speaker a scan hears, `Fixture Speaker` (`AA:BB:CC:DD:EE:02`).

```conformance
> Q2BT/1
< Q2BT/1 ok
> caps
< caps status power scan devices pair connect disconnect forget codec alias rename relay limit curve watch
> status
< status power=1 state=connected device=AA:BB:CC:DD:EE:01 name=Fixture%20Buds kind=headphones codec=SBC rate=48000 kbps=0 battery=80 output=bluetooth relay=0 alias=Vamp
> devices
< device addr=AA:BB:CC:DD:EE:01 name=Fixture%20Buds kind=headphones paired=1 connected=1 battery=80 limit=100 curve=even
< ok
> codec
< codec name=SBC rate=48000 available=SBC,aptX,LDAC choice=auto
> codec LDAC
< ok
> codec AAC
< err codec
> connect AA:BB:CC:DD:EE:01
< ok
> connect AA:BB:CC:DD:EE:09
< err no such device
> watch
< ok
> disconnect
<* ~ (status|device) .*
< ok
> disconnect
<* ~ (status|device) .*
< err not connected
```

```conformance
> Q2BT/1
< Q2BT/1 ok
> scan
< ok
> pair AA:BB:CC:DD:EE:02
< ok
> forget AA:BB:CC:DD:EE:02
< ok
> forget AA:BB:CC:DD:EE:02
< err no such device
```

```conformance
> Q2BT/1
< Q2BT/1 ok
> power off
< ok
> status
< ~ status power=0 state=off .*
> scan
< err power
> power on
< ok
```

```conformance
> Q2BT/2
< err version
```

```conformance
> Q2BT/1
< Q2BT/1 ok
> alias Den%20Q2
< ok
> status
< ~ status .* alias=Den%20Q2
> rename AA:BB:CC:DD:EE:01 Kitchen%20Buds
< ok
> devices
< device addr=AA:BB:CC:DD:EE:01 name=Kitchen%20Buds kind=headphones paired=1 connected=1 battery=80 limit=100 curve=even
< ok
> rename AA:BB:CC:DD:EE:01 Bad%22Name
< err name
> rename AA:BB:CC:DD:EE:09 Spare
< err no such device
> alias Vamp
< ok
> relay on
< ok
> status
< ~ status .* relay=1 alias=Vamp
> relay off
< ok
> limit AA:BB:CC:DD:EE:01 60
< ok
> curve AA:BB:CC:DD:EE:01 gentle
< ok
> devices
< device addr=AA:BB:CC:DD:EE:01 name=Kitchen%20Buds kind=headphones paired=1 connected=1 battery=80 limit=60 curve=gentle
< ok
> limit AA:BB:CC:DD:EE:01 100
< ok
> curve AA:BB:CC:DD:EE:01 steep
< err curve
```
