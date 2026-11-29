# Q2NET/1: the network

`q2netd`'s socket, `/run/vamp/net.sock` ([q2netd](../netd.md)), in [the common shape](README.md#the-common-shape): Wi-Fi's state, the saved networks, holding the radio up (Smart Wi-Fi) and network time. SSIDs and passphrases are percent-encoded both ways.

| Command | Answer |
| --- | --- |
| `status` | `status state=off\|searching\|scanning\|associated\|connected ssid=... ip=... mac=AA:BB:CC:DD:EE:FF\|- smart=0\|1 held=SECONDS`: `mac` is the Wi-Fi interface's hardware address as the kernel reports it, upper-case hex with colons, `-` when the interface is absent ([q2netd: Status line](../netd.md#status-line)) |
| `scan` | the radio on (a 5 minute hold), then an `ap ssid=... signal=DBM secure=0\|1` line for each network heard, and `ok`; with the radio just on it first waits up to 5 s for `wpa_supplicant`, the connection's later lines answered after; `err scan` when it does not answer |
| `networks` | a `network ssid=...` line for each saved network, and `ok` |
| `add SSID PASSPHRASE`, `add SSID` (an open network) | `ok`, `err saved already`, `err network` |
| `forget SSID` | `ok`, `err no such network` |
| `join SSID` | `ok`: a join of that saved network begun, leaving the one joined (the radio turned on first if it is off, a 5 minute hold); its end comes to watchers, a `status ... state=connected ssid=SSID` line or `join failed ssid=SSID reason=key\|other`. Joining the network joined already does nothing. `err no such network`, `err card boot` with today's Vamp's `wpa_supplicant` ([q2netd: Joining](../netd.md#joining)) |
| `wake` | `ok`: the radio up, held Smart Wi-Fi's idle time (5 minutes) from now, as at a wake |
| `hold S` | `ok`: held up S seconds more |
| `off` | `ok`: the radio off now |
| `smart on`, `smart off` | `ok`: Smart Wi-Fi's turning off when nothing holds it, or the radio kept up |
| `time` | `time auto=0\|1 state=idle\|syncing\|external synced=SECONDS server=NAME`: Set Time Automatically (`[SYSSET] AUTOSYNCTIME`), whether a round is asking the servers now (`external` on a card boot, whose clock is today's Vamp's), when the last answer set the clock (seconds since 1970, 0 for none yet) and the server that gave it (`none`) ([q2netd: Network time](../netd.md#network-time)); capability word `time` |
| `watch` | `ok`; then `status ...`, `radio on`, `radio off` lines as they change, `time synced server=NAME` or `time failed` at the end of a round, and `join failed ssid=SSID reason=key\|other` when a `join` fails: `key` the passphrase refused (`wpa_supplicant`'s `WRONG_KEY`), `other` anything else (the network not heard, the association refused, no answer in 30 s) |
| `caps` | `caps status scan networks add forget join wake hold off smart time watch` |

```conformance
> Q2NET/1
< Q2NET/1 ok
> caps
< caps status scan networks add forget join wake hold off smart time watch
> networks
< network ssid=Home
< ok
> add Caf%C3%A9%20Two secret12
< ok
> add Home other123
< err saved already
> forget Caf%C3%A9%20Two
< ok
> forget Nowhere
< err no such network
> join Nowhere
< err no such network
> join Home
< ok
> status
< ~ status state=\S+ ssid=\S* ip=\S* mac=(-|[0-9A-F]{2}(:[0-9A-F]{2}){5}) smart=1 held=\d+
> time
< ~ time auto=[01] state=(idle|syncing|external) synced=\d+ server=\S+
> smart off
< ok
> smart on
< ok
> hold 60
< ok
> wake
< ok
> scan
< ~ ap ssid=\S+ signal=-?\d+ secure=[01]
<* ~ ap ssid=\S+ signal=-?\d+ secure=[01]
< ok
> watch
< ok
> off
<* ~ radio off|status .*|time .*
< ok
```

```conformance
> Q2NET/2
< err version
```

```conformance
> Q2NET/1
< Q2NET/1 ok
> add Upstairs wrongkey1
< ok
> watch
< ok
> join Upstairs
< ok
<* ~ status .*|radio .*|time .*
< join failed ssid=Upstairs reason=key
```
