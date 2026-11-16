#!/bin/sh
# tools/tailscaled.sh OUT: builds the Q2's tailscaled (docs/tailscale.md#the-binary) from Tailscale's
# source, for 32-bit little-endian MIPS with soft float, and stages it as OUT/.tailscale/tailscaled
# with its licence, to copy to the card's root. It is not part of tools/build.py: the rootfs has no
# room for it, and it needs Go and the network.
#   TS_VERSION (default v1.104.7) and GO (default go) override the pinned release and the go command;
#   go fetches the Go version tailscale.com's go.mod asks for (GOTOOLCHAIN=auto).
set -eu
OUT=${1:?usage: tools/tailscaled.sh OUT}
TS_VERSION=${TS_VERSION:-v1.104.7}
GO=${GO:-go}
# Userspace networking (the kernel has no TUN driver), its SOCKS5 and HTTP proxies for card apps,
# the CLI in the same binary (`tailscale` as argv[0]), MagicDNS names for the proxy, direct UDP to
# peers with NAT traversal (else every byte goes through a DERP relay), the LocalAPI's IPN bus, and
# Let's Encrypt's roots in case the system has none. Everything else is left out.
FEATURES=netstack,outboundproxy,cli,dns,nattraversal,udptransport,ipnbus,bakedroots
SRC=${XDG_CACHE_HOME:-$HOME/.cache}/q2-tailscale-src/$TS_VERSION
if [ ! -d "$SRC" ]; then
    git clone -q --depth 1 -b "$TS_VERSION" https://github.com/tailscale/tailscale "$SRC.part"
    mv "$SRC.part" "$SRC"
fi
mkdir -p "$OUT/.tailscale"
OUT=$(cd "$OUT" && pwd)
cd "$SRC"
TAGS=$(GOOS= GOARCH= "$GO" run ./cmd/featuretags --min --add=$FEATURES)
TAGS=$TAGS CGO_ENABLED=0 GOOS=linux GOARCH=mipsle GOMIPS=softfloat \
    ./build_dist.sh --strip -o "$OUT/.tailscale/tailscaled" ./cmd/tailscaled
cp LICENSE "$OUT/.tailscale/LICENSE"
ls -l "$OUT/.tailscale/tailscaled"
