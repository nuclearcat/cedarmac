#!/bin/sh
# SPDX-License-Identifier: MIT
# Create a same-channel interface for this process only. No UCI changes.
set -eu
if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
    echo "Usage: $0 AP_INTERFACE PEER_MAC [ping]" >&2
    exit 2
fi
ap=$1
shift
info=$(iw dev "$ap" info)
phy=$(echo "$info" | awk '$1 == "wiphy" {print "phy" $2}')
channel=$(echo "$info" | awk '$1 == "channel" && $3 ~ /^\(24/ {print $2}')
mac=$(echo "$info" | awk '$1 == "addr" {print $2}')
if [ "$(echo "$info" | awk '$1 == "type" {print $2}')" != AP ] ||
   [ -z "$phy" ] || [ -z "$mac" ] || [ -z "$channel" ] ||
   [ "$channel" -lt 1 ] || [ "$channel" -gt 11 ]; then
    echo "Expected a running 2.4 GHz AP on channel 1-11" >&2
    exit 1
fi

mon=now$$
sys=/sys/class/net/$mon
index=
cleanup() {
    if [ -n "$index" ] && [ -e "$sys/ifindex" ] && [ "$(cat "$sys/ifindex")" = "$index" ]; then
        iw dev "$mon" del
    fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

start_monitor() {
    iw phy "$phy" interface add "$mon" type monitor flags "$1" || return 1
    index=$(cat "$sys/ifindex") || return 1
    if [ "$1" = none ] && [ "$(cat "$sys/address")" != "$mac" ]; then
        ip link set dev "$mon" address "$mac" || return 1
    fi
    # A full v2 action frame plus the radiotap header needs 1,554 bytes.
    ip link set dev "$mon" mtu 1600 || return 1
    ip link set dev "$mon" up
}

mode=active
if ! start_monitor active 2>/dev/null; then
    # Some drivers reject the combination only when bringing it up.
    cleanup
    index=
    # Share the AP's address and channel. Hardware ACKs are not guaranteed.
    start_monitor none
    mode=shared
fi
echo "MONITOR $mode $channel"
"$(dirname "$0")/espnow" "$mon" "$@"
