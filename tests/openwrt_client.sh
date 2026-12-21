#!/bin/ash
# SPDX-License-Identifier: MIT
# Run by openwrt_client.py over SSH. No netifd, UCI, bridge or default route.
set -eu
umask 077

fail() {
    echo "FAIL $1"
    exit 1
}

check_radio() {
    # Stay on the active AP's channel. Never retune an idle or different radio.
    iw dev | awk -v phy="phy#${radio#phy}" -v freq="($freq" '
        $1 ~ /^phy#/ { match_phy=($1 == phy) }
        match_phy && $1 == "type" { ap=($2 == "AP") }
        match_phy && $1 == "channel" { if ($3 != freq) bad=1; if (ap) n++ }
        END { exit !n || bad }' || fail channel
}

cleanup() {
    trap - EXIT HUP INT TERM
    if [ -n "$pid" ]; then
        kill "$pid" 2>/dev/null || :
        wait "$pid" 2>/dev/null || :
    fi
    rm -f "$tmp/config" "$tmp/log" "$tmp/dhcp" "$tmp/script" "$tmp/lease" "$tmp/ping"
    if [ -n "$index" ] && [ -e "$sys/ifindex" ] && [ "$(cat "$sys/ifindex")" = "$index" ]; then
        iw dev "$dev" del || fail cleanup
    fi
    rmdir "$tmp"
}

# Let the host check overlapping prefixes before sending a test profile.
case "${SSH_CONNECTION:-}" in 192.168.4.*|192.168.5.*) fail management;; esac
routes=$(ip -4 route show) || fail routes
echo "ROUTES $(echo "$routes" | awk '$1 != "default" && $1 ~ /^[0-9]/ { printf "%s ", $1 }')"
read -r -t 10 radio freq n mac ssid psk || exit 1
case "$radio" in phy[0-9]|phy[0-9][0-9]) ;; *) fail radio;; esac
case "$freq" in 2412|2437|2462) ;; *) fail frequency;; esac
case "$n" in 4|5) ;; *) fail subnet;; esac
case "$ssid$psk" in *[!a-f0-9]*) fail profile;; esac
[ "${#ssid}" = 30 ] && [ "${#psk}" = 64 ] || fail profile
check_radio
dev="cedar$$"
sys="/sys/class/net/$dev"
prefix="192.168.$n"
gateway="$prefix.1"
pid=
index=
tmp=$(mktemp -d /tmp/cedar-test-XXXXXX)
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

cat > "$tmp/config" <<EOF
freq_list=$freq
network={
    ssid=$ssid
    scan_freq=$freq
    freq_list=$freq
    key_mgmt=WPA-PSK
    proto=RSN
    pairwise=CCMP
    group=CCMP
    psk=$psk
}
EOF
unset ssid psk
# Collect just the lease. Ignore routes, DNS and all other DHCP options.
cat > "$tmp/script" <<'EOF'
#!/bin/sh
if [ "$1" = bound ]; then
    echo "$ip $subnet $router" > "${0%/*}/lease"
fi
EOF
chmod 700 "$tmp/script"
iw phy "$radio" interface add "$dev" type managed addr "$mac" || fail interface
index=$(cat "$sys/ifindex")
echo 0 >"/proc/sys/net/ipv4/conf/$dev/forwarding"
if [ -f "/proc/sys/net/ipv6/conf/$dev/disable_ipv6" ]; then
    echo 1 >"/proc/sys/net/ipv6/conf/$dev/disable_ipv6"
fi
ip link set "$dev" up
: > "$tmp/log"
wpa_supplicant -D nl80211 -i "$dev" -c "$tmp/config" </dev/null >"$tmp/log" 2>&1 &
pid=$!
tries=0
until grep -q 'CTRL-EVENT-CONNECTED' "$tmp/log"; do
    kill -0 "$pid" 2>/dev/null && [ "$tries" -lt 17 ] || fail association
    sleep 1
    tries=$((tries + 1))
done
check_radio
udhcpc -f -i "$dev" -q -n -t 4 -T 2 -s "$tmp/script" </dev/null >"$tmp/dhcp" 2>&1 || fail DHCP
read -r address mask router < "$tmp/lease"
case "$address" in "$prefix".*) ;; *) fail address;; esac
[ "$router" = "$gateway" ] && [ "$mask" = 255.255.255.0 ] || fail gateway
ip addr add "$address/24" brd "$prefix.255" dev "$dev"
echo "UP $n"

# An SSH disconnect closes stdin. The timeout also bounds a stalled test.
while read -r -t 95 action; do
    case "$action" in
        ping)
            # With a deadline BusyBox also exits nonzero on partial loss.
            status=0
            ping -4 -q -I "$dev" -c 5 -s 960 -i 1 -w 8 "$gateway" >"$tmp/ping" 2>&1 || status=$?
            replies=$(awk '/^5 packets transmitted, [0-5] packets received/ { print $4 }' "$tmp/ping")
            case "$replies" in
                [0-4]) echo "LOSS $replies"; exit 1;;
                5) [ "$status" = 0 ] || fail ping;;
                *) fail ping;;
            esac
            echo PONG;;
        stats)
            echo "RX $(cat "$sys/statistics/rx_packets") $(cat "$sys/statistics/rx_bytes")";;
        exit) break;;
        *) fail command;;
    esac
done
check_radio
[ "$(grep -c 'CTRL-EVENT-CONNECTED' "$tmp/log")" = 1 ] || fail reconnect
if grep -q 'CTRL-EVENT-DISCONNECTED' "$tmp/log"; then fail disconnected; fi
echo DONE
