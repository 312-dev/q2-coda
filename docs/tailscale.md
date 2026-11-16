# Tailscale

**System Settings → Tailscale** (`Q2POD TAILSCALE`, off by default) runs Tailscale's `tailscaled` on the Q2 so card apps can reach servers on the owner's tailnet: a Navidrome at `https://macmini.tailnet.ts.net`, a `100.x` address, or a public name pointed at one. Code: `patch/tailscale.c`, the sign-in code's QR page in `patch/addon.c` (`addon_qr_show`), the proxy's client side in the Subsonic app (q2-subsonic's `internal/tlsroots/tailnet.go`).

## Using it

1. Copy the `.tailscale` folder ([The binary](#the-binary)) to the card's root, so the card has `.tailscale/tailscaled`.
2. **System Settings → Tailscale**, turn the switch on. The status row says **Connecting**, then **Needs sign-in**.
3. **Sign In**: a QR code and a short address (`login.tailscale.com/a/…`) appear. Scan it with a phone signed in to the tailnet and approve the Q2 (it asks to be named `shanling-q2`). The QR page closes, the Q2 shows **Connected to Tailscale**, and the status reads **Connected as shanling-q2**.
4. Card apps that know the proxy (the Subsonic app from its tailnet release on) now reach tailnet servers. Everything else (the App Store, Spotify, radio, scrobbling, updates) goes straight to the internet as before.

**Sign Out** asks first, then logs the node out (`/localapi/v0/logout`); the key in `/mnt/data/tailscale` is discarded by tailscaled, and the next Sign In makes a new node. The switch off stops tailscaled; the Q2 stays signed in and reconnects when it is turned on again.

The status row reads **Off**, **Not on the card** (no `.tailscale/tailscaled`), **Connecting**, **Needs sign-in**, **Waiting for sign-in** (Sign In pressed), **Waiting for approval** (the tailnet requires device approval), **Disconnected** (tailscaled's prefs say not to run; **Connect** starts it) or **Connected as** the Q2's tailnet name.

## How it works

### Userspace networking

The Q2's kernel (5.10.21) has no TUN driver (no `tun` strings in it), so tailscaled runs with `--tun=userspace-networking`: Tailscale's gVisor netstack in the process, and nothing in the kernel's routes, interfaces or `/etc/resolv.conf` changes. A program reaches the tailnet only through tailscaled's local proxies, which `ts_start` turns on: SOCKS5 at `127.0.0.1:1055` and an HTTP `CONNECT` proxy at `127.0.0.1:1056`. Sign In's prefs say `CorpDNS: false` (`tailscale up --accept-dns=false`), so tailscaled never tries to point the system's DNS at MagicDNS, which nothing outside the proxy could reach. The proxy still resolves MagicDNS names: tailscaled looks a name up in its netmap first, then in the system resolver, and dials a tailnet address through netstack.

### The daemon

`tailscale_poll` runs from `ringnav_sleep`, paced to `TS_POLL_MS`. With the switch on and USB storage not holding the card it starts tailscaled if it is not running (at boot, when the switch goes on, when the card comes back, and `TS_RESTART_MS` after it died):

```sh
GOMEMLIMIT=40MiB /mnt/mmc/.tailscale/tailscaled --tun=userspace-networking \
  --statedir=/mnt/data/tailscale --socket=/tmp/tailscaled.sock \
  --socks5-server=127.0.0.1:1055 --outbound-http-proxy-listen=127.0.0.1:1056 \
  --port=0 --no-logs-no-support >/dev/null 2>&1 &
```

- The binary runs from the card, in place: copying 18 MB into `/tmp` would take that much of the Q2's 128 MB RAM for good, and `/mnt/data` (17.7 MB) and the rootfs (about 200 KB free) cannot hold it. Its code is paged in from the card as it runs and can be dropped again under memory pressure. So USB storage must not find it running: `ringnav_usbmode` calls `tailscale_card_away`, which stops it and waits up to `TS_AWAY_MS`, and the poll starts it again once the computer has given the card back.
- Its state, the node key among it, is in `/mnt/data/tailscale`, never on the card: a lent or lost card carries no key.
- Its output goes nowhere: tailscaled logs the sign-in URL. `--no-logs-no-support` turns off log upload (the build leaves log upload out anyway).
- `GOMEMLIMIT` asks Go's collector to keep the heap under 40 MB on a device with no swap. ponytail: set without a measurement on the Q2; lower it after measuring RSS there ([Hardware test plan](#hardware-test-plan)).
- `--port=0`: a random UDP port for WireGuard, so nothing about the Q2 needs a fixed port.

### LocalAPI

demo talks to tailscaled through its LocalAPI, HTTP over the Unix socket `/tmp/tailscaled.sock` (`Host: local-tailscaled.sock`), one request at a time with HTTP/1.0 so tailscaled closes the connection after its reply. The socket is non-blocking: a request is written once (it is far under the socket's buffer), and each poll reads what has come, so the UI thread never waits on tailscaled; a reply not finished in `TS_WAIT_MS` is dropped.

| Request | When | Body |
| --- | --- | --- |
| `GET /localapi/v0/status?peers=false` | every `TS_STATUS_MS` (10 s), every `TS_SEEN_MS` (1 s) while the Tailscale page or its QR page is up | |
| `POST /localapi/v0/start` | Sign In, Connect | `{"UpdatePrefs":{"ControlURL":"https://controlplane.tailscale.com","WantRunning":true,"CorpDNS":false,"Hostname":"shanling-q2"}}` |
| `POST /localapi/v0/login-interactive` | Sign In, after start | |
| `POST /localapi/v0/logout` | Sign Out | |

From the status it reads `BackendState` (`Running`, `NeedsLogin`, `NeedsMachineAuth`, `Stopped`; anything else is Connecting), `AuthURL` and `Self`'s `DNSName`, whose first label is the name shown. A failed start, login or logout says "Tailscale didn't answer" and drops the rest of that sign-in.

### Signing in

Sign In sends start and login-interactive. tailscaled then fetches a login URL from the control server, which the next status carries as `AuthURL`. `ts_qr_write` encodes it with Nayuki's QR Code generator (byte mode, error correction L, version 1 to 7, which fits addon.c's 186 px plate at 4 px a module or more) and writes `/tmp/q2-tailscale.qr` in the card apps' QR file format (`addr`, `note`, `qrsize`, `qr`: the rows in hex, the leftmost module the high bit); `addon_qr_show` opens the QR page on it, titled Tailscale, with the URL without `https://` as its address and no PIN (the page hides its PIN heading when a file has none). The status is then asked every second; once it says `Running` the QR page closes, the file is removed and a toast says "Connected to Tailscale". Return on the QR page leaves it; the URL stays good for a while, so Sign In again shows the same code.

The URL is a credential of sorts (whoever opens it first can add their device to the URL's tailnet... the reverse: it lets an approver sign the Q2 into theirs), so it is shown only on the screen: tailscaled's output is discarded, the QR file is in `/tmp` (RAM) and removed once the Q2 is connected or tailscaled stops, and nothing logs it.

### What card apps read

`/tmp/q2-tailscale.state`, rewritten whenever it changes, `key=value` lines:

```
state=running
name=shanling-q2
proxy=socks5://127.0.0.1:1055
httpproxy=http://127.0.0.1:1056
```

`state` is one of `off`, `missing`, `starting`, `needs-login`, `needs-approval`, `stopped`, `running`. The proxy lines are there only while it is `running`. An app that finds no file, or no `proxy`, treats the tailnet as unreachable; a sign-in or connection error page can then say "Turn on Tailscale in System Settings" when the server's address is a tailnet one.

Only tailnet traffic should use the proxy. The environment cannot say that (`ALL_PROXY` would send everything through tailscaled, and `NO_PROXY` cannot name "whatever resolves to 100.64.0.0/10"), so the choice is the app's, per connection. The Subsonic app's rule ([q2-subsonic](https://github.com/andsuor/q2-subsonic), `internal/tlsroots/tailnet.go`): through the SOCKS5 proxy if the host is a Tailscale address (`100.64.0.0/10`, `fd7a:115c:a1e0::/48`), a name ending in `.ts.net`, or a name the normal resolver answers with a Tailscale address (a public domain pointed at a tailnet IP); otherwise direct. The proxy is given the host name, so tailscaled resolves it (MagicDNS) and the TLS certificate is checked against that name exactly as without the proxy.

### Smart Wi-Fi

The Tailscale page and the QR page count as pages that use the network (`smart_wifi.c` `net_page_open`): while either is up, Smart Wi-Fi keeps the radio on, so a sign-in is not cut off by the screen going dark. tailscaled running does not count. It keeps a DERP connection and WireGuard keepalives open, which would hold the radio on forever; instead, with nothing else using the network, Smart Wi-Fi turns the radio off after its idle time as usual, tailscaled loses its link and waits, and reconnects (a few seconds) when the radio comes back for whatever needs it. A card app streaming or syncing through the tailnet is a running card app, which keeps the radio on itself.

## The binary

`tools/tailscaled.sh OUT` builds tailscaled from Tailscale's source and stages `OUT/.tailscale/tailscaled` and its `LICENSE`, to copy to the card. It is outside `tools/build.py` because it needs Go and the network, and the rootfs has no room for it.

- Version: Tailscale **v1.104.7** (`TS_VERSION`), built with the Go its `go.mod` asks for (1.27.4; `GOTOOLCHAIN=auto` fetches it).
- `GOOS=linux GOARCH=mipsle GOMIPS=softfloat CGO_ENABLED=0`, `build_dist.sh --strip` (`-s -w`).
- Feature tags: `featuretags --min --add=netstack,outboundproxy,cli,dns,nattraversal,udptransport,ipnbus,bakedroots`, every other feature omitted (`ts_omit_*`): no SSH, Taildrop, Serve, exit node, subnet routes, log upload, web client, Drive, systray, kube, AWS.
- One binary: `cli` embeds the CLI (`ts_include_cli`), so `tailscale` is the same file run under that name, for debugging over adb. It adds about 0.9 MB.
- Size: **18,481,343 bytes** (17.6 MiB). Without the CLI 17,563,839; with only `netstack,outboundproxy,cli` 17,432,767, which is not worth giving up MagicDNS and direct connections for.

## Memory and CPU

Measured only under `qemu-mipsel` (user mode) on the build machine, which adds its own translation cache to the RSS, so these are upper bounds; the Q2's own numbers are in the [hardware test plan](#hardware-test-plan).

| Measure | tailscaled under qemu | A trivial Go program under qemu |
| --- | --- | --- |
| RSS, started, signed out | 49.9 MB | 12.9 MB |
| RSS, after asking for a login URL | 71.5 MB (49.6 MB anonymous) | |

ponytail: no figure for the Q2 itself yet, nor while streaming. If its RSS idle is over about 30 MB, or `top` shows it over a few percent of CPU while a song streams through it, playback is at risk on a 128 MB device; lower `GOMEMLIMIT` first.

## Tests

- `test/fw/test_tailscale.py`: the poll and the page against a fake tailscaled (the socket calls stubbed, a LocalAPI answering from a dict): nothing while off, the start command, Not on the card, a reply read across polls, a request past its deadline, a daemon not listening yet, restart after 30 s, Sign In through the QR page to the toast, the QR file's rows (finder patterns and timing row), Sign Out's confirmation, the switch off removing the proxy, USB storage, a failed request. With `Q2_TS_QR_OUT=FILE` the QR test also writes the QR file, to decode outside the suite (OpenCV's `QRCodeDetector` reads it back as the URL).
- `test/patch.py`: the Tailscale page wakes Smart Wi-Fi's radio.
- q2-subsonic `internal/tlsroots/tailnet_test.go`: which destinations use the proxy, none while not running, caching, and an HTTPS request end to end through a SOCKS5 server with its certificate checked.

## Hardware test plan

On the user's Q2 with a `--dev` build (q2remote or adb):

1. **Install:** copy `.tailscale/` to the card's root; install the build. `ls -l /mnt/mmc/.tailscale/tailscaled` is 18,481,343 bytes.
2. **Off by default:** System Settings → Tailscale shows the switch off, status Off; `ps | grep tailscaled` shows nothing; no `/tmp/q2-tailscale.state`.
3. **On:** switch on. Within a few seconds `ps` shows tailscaled; status Connecting, then Needs sign-in. `cat /tmp/q2-tailscale.state` says `state=needs-login` and no proxy.
4. **Memory, idle:** `grep -E 'VmRSS|RssAnon|RssFile' /proc/$(cat /tmp/tailscaled.pid)/status` and `free` before and after step 3. Record both.
5. **Sign in:** Sign In. The QR page shows "Tailscale", a QR code and `login.tailscale.com/a/…`, no PIN. Scan with the phone, approve. The page closes, "Connected to Tailscale" shows, status "Connected as shanling-q2" (or the name the tailnet gave). The Q2 appears in the admin console. `/tmp/q2-tailscale.qr` is gone.
6. **Proxy:** `cat /tmp/q2-tailscale.state` has `proxy=socks5://127.0.0.1:1055`. Over adb, `/mnt/mmc/.tailscale/tailscaled` run as `tailscale` is the CLI: `ln -sf /mnt/mmc/.tailscale/tailscaled /tmp/tailscale; /tmp/tailscale --socket=/tmp/tailscaled.sock status` lists the Mac mini.
7. **Subsonic:** install the q2-subsonic build with the proxy; sign in to `https://macmini.tail5d173a.ts.net`. Browse and stream a FLAC for 10 minutes: no stutter. Meanwhile `top -b -n 5 -d 2 | grep -E 'tailscaled|hciplayer|q2-subsonic'` and the RSS as in step 4; record CPU and RSS while streaming.
8. **Public name on a tailnet IP:** sign in to `https://navidrome.graysons.network` only if its certificate is valid there (it currently serves plain http on :4533, which the app refuses).
9. **Smart Wi-Fi:** with Smart Wi-Fi on and nothing playing, leave the Q2 on Home for 6 minutes: the radio goes off although tailscaled runs. Open Tailscale: the radio comes back and the status returns to Connected within about 10 s. With the QR page open and the screen off, the radio stays on.
10. **USB storage:** plug in to a computer. tailscaled is gone (`ps`), the card mounts on the computer. Eject, Return: tailscaled is back within a second or two and the status returns to Connected.
11. **Reboot:** with the switch on, reboot: tailscaled starts once the card is mounted and reconnects without a sign-in.
12. **Sign Out:** Sign Out, confirm. Status Needs sign-in; the node shows as logged out in the admin console. Switch off: tailscaled stops, `state=off`.
