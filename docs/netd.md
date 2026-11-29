# q2netd

VampOS's network service ([roadmap: Who owns what](vamp-os.md#who-owns-what)), Wi-Fi and network time with no `demo` ([vamp-os-base](vamp-os-base.md)). The DLNA renderer is `q2dlnad`'s ([q2dlnad](dlnad.md)); LocalSend and Car Remote's TCP side, and a Wi-Fi page in `q2ui`, are later slices.

| What | Where |
| --- | --- |
| Source | `netd/q2netd.c`, `netd/Makefile` |
| In the image | `/usr/bin/q2netd`, the `q2netd` service (`os/package/q2netd`, `/etc/sv/q2netd`), with Buildroot's `wpa_supplicant` 2.11 (nl80211, its internal TLS), BusyBox's `udhcpc` and BusyBox's `ntpd` (`-q`, no server) as its children |
| Tests | `test/netd.py` (this machine, a stand-in `wpa_supplicant`), `test/os_image.py`'s boot |

## What it does

| Duty | How | From |
| --- | --- | --- |
| **The radio on** | `ifconfig wlan0 up`, then `wpa_supplicant -Dnl80211 -iwlan0 -c/mnt/data/wpa_supplicant.conf -O/var/run/wpa_supplicant`, as stock's `wifi_connect.sh` starts it, plus `-O` for the control socket q2netd speaks to (so no `ctrl_interface` line is needed in stock's file); started again at most every 10 s if it ends (no `wlan0` makes it end at once) | read: stock's `wifi_connect.sh` |
| **The radio off** | `wpa_supplicant` and `udhcpc` stopped, `ifconfig wlan0 down`: where stock's `networkStop` ends ([boot: Rockbox](boot.md#rockbox)'s `WIFI_OFF`); the module (`8733bs`) stays loaded, as it holds Bluetooth's power line | read: [boot](boot.md#rockbox), [hardware](hardware.md) |
| **DHCP** | `udhcpc -f -i wlan0 -S` once `wpa_supplicant`'s `STATUS` says `wpa_state=COMPLETED`, stopped when it does not; its default script writes `/etc/resolv.conf` (a link to `/tmp`) | Buildroot's BusyBox |
| **Smart Wi-Fi** | The radio goes off after 5 minutes with nothing holding it ([internals: Smart Wi-Fi](internals.md#smart-wi-fi)). Holds: the first 30 minutes after the start when networks are saved (`REMOTE_BOOT_MS`'s), Q2NET/1's `wake` (5 minutes) and `hold S` (a card app running sends `wake` every 60 s: `q2pkgd`'s `app-run`, [Packages](platform/packages.md#starting-and-stopping-q2pkg1)), and `/tmp/q2remote.used` changed (a new file renamed into place or a newer time), which the Wi-Fi adbd writes when it lets a computer in, holding it 30 minutes (`REMOTE_HOLD_MS`'s, [adb: Smart Wi-Fi](adb.md#adb-over-wi-fi)). `smart off` keeps it on. With no saved network it starts off | the payload's rule, by its docs |
| **The saved networks** | Stock's `/mnt/data/wpa_supplicant.conf`, edited by `q2netd` itself: `add` appends a `network={ ssid="..." psk="..." }` block (or `key_mgmt=NONE` for an open network), `forget` removes the block with that SSID, the rest of the file kept byte for byte, then `RECONFIGURE`. A name or passphrase the file cannot quote (a `"`, a `\`, control bytes), an SSID over 32 bytes or a passphrase outside 8 to 63, and a name saved already, are refused | stock's file format |

Decision: `q2netd` edits the file rather than `wpa_supplicant`'s `SAVE_CONFIG`, which needs `update_config=1` in a file stock wrote and rewrites the whole file in its own order; editing keeps every line stock and today's Vamp put there ([User data](vamp-os.md#user-data)).

## Joining

`add` saves a network but does not move to it: with one joined, `wpa_supplicant` stays on it. Q2NET/1's `join SSID` moves to the saved network named, as a tap on a saved row of today's Wi-Fi page does, and says why one failed, as that page's "Wrong password" and "Couldn't connect" do ([internals: Wi-Fi page flows](internals.md#wi-fi-page-flows)).

| | Here |
| --- | --- |
| **The select** | The radio on first (a 5 minute hold, as a scan's), then, once the control socket answers, `LIST_NETWORKS` for the network's id (its name matched as `wpa_supplicant` writes it, `printf_encode`'s `\xNN` for bytes past ASCII) and `SELECT_NETWORK ID`, which leaves the network joined and disables the rest. A join of the network joined already (`STATUS` `COMPLETED` with its name) selects nothing. A second `join` replaces the first; the radio's off ends one untold |
| **Its end** | Watched on a second control socket `ATTACH`ed for events: `CTRL-EVENT-CONNECTED` with the network's id (or `status` turning `connected` with its name) is joined; `CTRL-EVENT-SSID-TEMP-DISABLED` with its id failed, `key` when its `reason=WRONG_KEY`, `other` for any other reason (`CONN_FAILED` after association rejects); no end within 30 s (stock's longest join: `network_checkstatus`'s 15 s and 15 more while associated) failed `other`, which is how a network not heard ends. Either way `ENABLE_NETWORK all` then lets `wpa_supplicant` go back to the others |
| **Told** | `join failed ssid=SSID reason=key\|other` to watchers; a join that works shows as `status` lines, ending `state=connected ssid=SSID` |
| **On a card boot** | With today's Vamp's `wpa_supplicant`, `err card boot`: nothing is changed beside it |

`WRONG_KEY` is `wpa_supplicant`'s own verdict (`events.c` `could_be_psk_mismatch`: the AP dropped the station in the 4-way handshake), the one today's page reaches by sampling `wpa_state` for `4WAY_HANDSHAKE` that never came to `COMPLETED`; read from the event it does not depend on a sample catching the handshake.

Decision: the reason is an event, not a `status` field. A failure is a moment: `wpa_supplicant` goes on trying, and `status` describes the link as it is, whose fixed fields clients and the transcripts match whole. The page that asked for the join is the one that shows why, and it watches, as `time failed` is told only to watchers.

## Network time

Stock's `networktime_adjust_thd` (`0x5054b0`, read from `demo`'s binary): once a second, with Wi-Fi connected and its flag set, it runs `ntpdate` against `time.nist.gov`, `time.apple.com`, `cn.pool.ntp.org` and `time.windows.com` in turn until one answers (`toolsGetNetworkTime`: no `no server` in its output), then clears the flag and writes the system clock to the RTC (`toolsSetRtcTime`) whether one answered or not. The flag is set at each connect (`network_checkstatus`) while Set Time Automatically is on, and when the switch is turned on. `q2netd` does the same:

| | Here |
| --- | --- |
| **The switch** | `[SYSSET] AUTOSYNCTIME` in `config.ini`, looked at once a second (its time and size): 1 is on and anything else off, as `config_init` reads it; a file without the key reads as stock's own file, which says 1. Turned on, a round is due at once (or at the next connect) |
| **A round** | At each connect (the state turning `connected`) with the switch on: `ntpd -n -q -p SERVER` for each of `time.nist.gov`, `time.apple.com`, `0.pool.ntp.org` (today's Vamp's in place of stock's China-only pool, `NTP_POOL` in `tools/build.py`) and `time.windows.com`, the next only when one fails, then Q2SYS/1 `time save`, `q2sysd`'s RTC write ([q2sysd: The clock](sysd.md#the-clock)). One round a connect; staying connected asks nothing more |
| **A server's time** | BusyBox's `ntpd -q` stands in for `ntpdate`: it steps or slews the clock once and ends 0, or gives up 10 s with no answer (50 s more once one has answered) and ends on its alarm; `q2netd` stops one still running at 70 s |
| **The radio** | A round holds it up: Smart Wi-Fi's off waits for the round's end |
| **Told** | `time synced server=NAME` or `time failed` at a round's end; Q2NET/1 `time` answers the switch, whether a round runs, and the last answer's time and server |

On a card boot no round runs: today's Vamp's own `networktime_adjust_thd` keeps the clock (`time` answers `state=external`).


Automatic Time Zone (`[Q2POD] AUTOZONE`, `q2gate`'s `set autozone`) is not looked up here. ponytail: today's `patch/autozone.c` asks `ipinfo.io` and `ipapi.co` for the zone after a join and saves the table's entry that matches; the same lookup in `q2netd` on the image's libcurl, writing `[SYSSET] TIMEZONE` under `config.ini`'s lock, would lift it ([gate](gate.md)).

## On a card boot

Run from the card by today's Vamp ([card boot](vamp-os-base.md#card-boot)), Wi-Fi is the developer's way to today's adbd outside the chroot, so `q2netd --card-boot` (the run script passes it when rcS has marked the boot) never takes it down: a `wpa_supplicant` already running (today's Vamp's) is left exactly as it is, with nothing started, stopped or restarted beside it and no `ifconfig` (`status state=external`); with none, the radio comes up on the saved networks and stays up. Either way Smart Wi-Fi's idle off does not apply and `off` and `smart on` answer `err card boot`.

## Status line

`status` is `status state=S ssid=SSID ip=IP mac=MAC smart=0|1 held=SECONDS`. `mac` is the wlan interface's hardware address, read from `/sys/class/net/wlan0/address` (under `--root`) at each `status` and never kept: upper-case hex with colons, `AA:BB:CC:DD:EE:FF`, or `-` when the interface is absent or its text is no address. It identifies the owner's device, so it only goes to a client of the socket (which holds the permission check above) and `q2netd` never writes it to its log. It is read whatever the radio's state, the kernel keeping the address while the interface is down. Clients match fields by name, so `mac` was added beside the others without moving them.

## Q2NET/1

On `/run/vamp/net.sock`: its protocol is Vamp API 1's network page, [Q2NET/1](platform/network.md), with its commands, events, capability words and the transcripts its conformance test replays here.

Only root and a package whose user is in the `network-hold` group get past the hello; anyone else is answered `err permission` and logged ([Packages: Users and groups](platform/packages.md#users-and-groups), `test/perm.py`). The socket is mode 0660 and that group's. From its bind on: it is made under umask 077, so its owner's alone, then given the group and 0660 (`perm/q2perm.h` `q2perm_bind`), so whatever umask the service starts under it is never open to all in between.

## Tests

`python3 test/netd.py` (pytest) runs `q2netd` for this machine with a stand-in `wpa_supplicant` (a Python program on its control socket: `STATUS`, `SCAN`, `SCAN_RESULTS`, `RECONFIGURE`, `LIST_NETWORKS` from the file, `ATTACH`, and `SELECT_NETWORK` answered with the events a join ends in) and logging commands for `ifconfig` and `udhcpc`: the radio on with a saved network and `udhcpc` only after `COMPLETED`, off with none; Smart Wi-Fi going off after the boot hold, `wake`, `hold`, the use mark's 30 minutes and `smart off`; `add` and `forget` against a file whose other lines must survive, with UTF-8 and spaces in a name and each refusal; a scan's names encoded; another version refused. A scan as the radio comes on, its stand-in's control socket made 1.5 s late, waits for it and answers its networks; one made 8 s late is `err scan` after 5 s (`WPA_READY_MS`). Joins: connected to one network, `join` of a second (a UTF-8 name, found by `LIST_NETWORKS`'s escaped text) and then a third selects each and enables the rest after, the status follows, an unsaved name is refused and the network joined already selects nothing and fails nothing; a join with the radio off turns it on and selects; a stand-in refusing the passphrase (`WRONG_KEY`, after a `reason=15` disconnect) is told `reason=key`, one rejecting the association (`CONN_FAILED`) and one never heard (the timeout, `--join-timeout 2`) `reason=other`, each with the rest enabled after. Copies telling every failure `key`, never enabling the rest, or matching the name unescaped each fail them. Copies without the idle off, starting `udhcpc` before association, quoting anything, ignoring the use mark, scanning before the control socket is there or waiting for it with no end each fail it (`Q2NETD_SOURCE`). Network time, against a stand-in `ntpd` (a script that logs its server and answers for the one a file names) and a stand-in `q2sysd` socket: a connect asking stock's servers in turn to the first that answers and then `time save`, `time synced` told, one round a connect and another at the next; no server answering still writing the RTC and telling `time failed`; `AUTOSYNCTIME` 0 or 2 (with a decoy 1 in another section) asking nothing until it is 1; a round holding the radio past the boot hold (the stand-in's control socket 0.5 s late, so the first `STATUS` goes unanswered and the address is seen at the third, 6 s in); a card boot asking nothing. Copies with no round at a connect, another round after a failed one, the servers out of order, not stopping at the first answer, the RTC written only after an answer or never, any value but 0 on, the key read from any section, the switch's turn on not asking, the radio's off not waiting, a card boot asking, or nothing told each fail them. Two card-boot cases (today's `wpa_supplicant` running: left alone and `off` refused; none: brought up and kept up past the idle time) are in it too, and copies that ignore the running one or accept `off` fail them. `test/os_image.py`'s boot: the image's `q2netd` answers Q2NET/1, and after the boot's adb check the Wi-Fi adbd's login holds the radio on for about 30 minutes. Its card boot runs as a Q2 would, rcS and `runsvdir` in the sandbox beside stand-ins for today's Vamp's `wpa_supplicant`, `udhcpc` and Wi-Fi adbd on 5555, with networks saved: `q2netd` reports `external`, both stand-ins still run, port 5555 still answers as the outer adbd, there is one `wpa_supplicant` and no `ifconfig` was run. Without `--card-boot` (`--perturb netd-card`) it brings `wlan0` up beside them and both checks fail; `--perturb netd-off` fails the first. `status`'s `mac` is read from a fixture `sys/class/net/wlan0/address` (the locally administered `02:00:00:00:00:01`, never a real address): the kernel's lower-case text with its newline answered upper-case and between `ip` and `smart`, `-` once the file is gone, a new address seen at the next `status`, and a run's log with the address in no spelling. Copies that log it, or keep an address after the interface has gone, each fail them. Its `test_conformance_*` tests replay [network.md](platform/network.md)'s transcripts against it and check that every capability word is sent by one ([conformance](platform/README.md#conformance)). Started under umask 0 and held just after its bind (`Q2PERM_BIND_PAUSE`, `conformance.BindPause`), its socket is already its owner's alone there and 0660 once it is listened on; a `perm/q2perm.h` whose `q2perm_bind` sets no umask (`Q2PERM_DIR`) fails it at 0777.

## Needs a Q2

`wlan0` associating under this `wpa_supplicant` with the saved networks, DHCP and DNS on a real network, the radio's power when `wlan0` is down (whether `ifconfig down` alone saves what stock's off saves), how long `wpa_supplicant` takes to associate after a `wake`, and network time on a real network: with Wi-Fi saved and Set Time Automatically on, the RTC set a day wrong first (Q2SYS/1 `time set`), boot, connect, and `q2netd`'s log says `time: set from time.nist.gov` (or the next) and `date` is right, and `hwclock -r -u` over adb agrees with `date -u`.
