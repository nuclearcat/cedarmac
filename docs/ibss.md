# Ad-hoc networking without an AP

**[Two M5StickCs](#two-esp32-boards) exchanged 20 pings over the air**
without an AP. Each board took a turn creating the independent basic
service set (IBSS). This open lab prototype has
no authentication, encryption or routing. Use only on an isolated network
with test data. Linux interoperability is tracked in
[CedarMAC #8](https://github.com/nuclearcat/cedarmac/issues/8).

## Use the API

1. Enable `CONFIG_CEDARMAC_IBSS` in a [CedarMAC API build](api.md#build-your-own-application).
   It defaults to off. Create the default station netif, initialize Wi-Fi
   and select `WIFI_MODE_STA`. Use a distinct
   [static IP address](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_netif_programming.html)
   on each peer. The driver supplies no DHCP server.
2. While Wi-Fi is stopped, call `cedarmac_ibss_start(&config)` in place of
   `esp_wifi_start()`. Set `ssid`, `ssid_len` (1–32 bytes) and `channel`
   (1–11, within the country settings). The driver copies the
   [configuration](../components/cedarmac/include/cedarmac_ibss.h).
3. Poll `cedarmac_ibss_get_status(&status)`. An active network raises the
   station netif. There is no AP association or `WIFI_EVENT_STA_CONNECTED`.
   Check `status.active` and `status.peers` before testing IP traffic.
4. Call `esp_wifi_stop()` to leave and discard the IBSS settings. The
   normal station profile and home channel survive. A subsequent
   `esp_wifi_start()` uses ordinary Wi-Fi.

With `create = false`, the radio waits for a compatible beacon and returns
to listening when all peers expire. With `create = true`, it listens for
1.1 seconds first. It creates a network only if none matches and keeps
beaconing when alone. Set a locally administered unicast `bssid` to pin
the network. All-zero selects the first compatible network or chooses a
random local BSSID on creation. The radio stays with that BSSID while
active. Start one creator first to avoid separate networks.

## Two ESP32 boards

Use the [Wi-Fi test firmware](api.md#two-board-wi-fi-test) with
`sdkconfig.pair.defaults` on **both** ESP32s. Run this in an isolated lab.

```sh
python tests/wifi_pair.py --case ibss --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1
```

The boards use a temporary open network on channel 6 and static IPv4
addresses. One creates the network, the other joins. Both must transmit
and receive beacons, receive unicast ACKs and get five ping replies.
After the creator stops, the listener must return to discovery. The
runner swaps the roles and repeats with a fresh network name.

Two M5StickCs returned all 20 pings with both startup orders. Each board
reported transmitted and received beacons, unicast ACKs and peer expiry
when acting as the listener. An earlier run missed one of the first
five pings. The runner now allows 1.7 seconds for the initial survey
and interface startup before checking discovery and sending traffic.

## Volunteer hardware check

Use an ESP32 and a spare Linux radio that supports
[IBSS](https://wireless.docs.kernel.org/en/latest/en/users/documentation/iw/vif.html#ibss-ad-hoc).
Use a dedicated, unmanaged interface on a radio you control. The
[example](../main/ibss_example.c) uses an open test network on channel 6,
static IPv4 and no saved Wi-Fi credentials.

**Linux creates first.** In the project root, with ESP-IDF activated,
set `PORT` to the test board's port. Flashing replaces its firmware.

```sh
ibss_build() {
    idf.py -B build-ibss -D SDKCONFIG="$PWD/sdkconfig.ibss" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.ibss.defaults" "$@"
}
ibss_build build
ibss_build -p "$PORT" flash monitor
```

The ESP32 should report `Listening`. In another terminal, set `LAB_PHY`
to the spare radio's PHY name. Use a new interface name for this test.

```sh
sudo iw phy "$LAB_PHY" interface add cedar-lab0 type ibss
sudo ip address add 192.0.2.2/24 dev cedar-lab0
sudo ip link set cedar-lab0 up
sudo iw dev cedar-lab0 ibss join CedarMAC-IBSS 2437 fixed-freq
ping -I cedar-lab0 -c 4 192.0.2.1
```

Look for `Joined`, one peer, increasing beacon and ACK counters and
`Echo replies 4/4` from the ESP32. Check the reverse ping from Linux too.
Leave the network with `sudo iw dev cedar-lab0 ibss leave`. After ten
seconds without peer traffic the ESP32 should return to `Listening`.

**ESP32 creates first.** Exit the monitor. Run `ibss_build menuconfig`,
enable `CEDARMAC_IBSS_EXAMPLE_CREATE` and save. Run
`ibss_build -p "$PORT" flash monitor`. Wait for `Created`, then repeat
the Linux join and ping commands. Leave the network and remove only the
test interface with `sudo iw dev cedar-lab0 del`.

Report the ESP32 board, Linux driver, creator, ping counts and whether
beacon and ACK counters advanced in [#8](https://github.com/nuclearcat/cedarmac/issues/8).
Keep addresses, personal network names and full logs private.

## Scope and evidence

- The host tests run two lwIP interfaces through the MAC, exercise ARP
  and ping in both directions, swap creators and check frame sizes,
  duplicates, peer expiry, DMA settings and retry limits.
- The creator uses 100 TU beacon intervals. Peers can join intervals
  of 20–1000 TU with a zero ATIM window. Each interval has a randomized
  contention delay. An earlier peer beacon cancels the pending beacon.
  Later peer timestamps advance a software clock. On-air timestamp
  precision and interoperability with a Linux peer still need tests.
- Up to eight peers are tracked. Transmit uses 1 Mbps on a fixed channel.
  The peer must support that legacy rate. There is no automatic network
  merge, mesh forwarding, power save, concurrent AP, ESP-NOW or
  [four-address bridging](wds.md) in this mode.
