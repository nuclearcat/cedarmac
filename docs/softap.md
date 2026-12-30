# SoftAP on the original ESP32

SoftAP creates a local 2.4 GHz network. A phone or laptop can obtain an IPv4
address and reach the board at [http://192.168.4.1/](http://192.168.4.1/).
The standalone AP excludes the station profile. A [combined build](#simultaneous-station-and-ap)
lets the ESP32 use a separate upstream connection. The AP provides local
access to the board. [Client isolation](#client-isolation) is on by default.
For two local networks, see [two SSIDs on one radio](#two-virtual-softap-networks).

For a WPA3-only or mixed WPA2/WPA3 network, use the
[ESP-IDF SoftAP API](api.md#wpa3-personal) and provide the password in
RAM. The standalone example below stores a derived WPA2 key.

## Build a private AP

Run these commands in Bash from the repository root. The example assumes
the [ESP-IDF setup](../README.md#standalone-run) and an adjacent ESP-IDF tree.

```sh
. ../esp-idf/export.sh
umask 077
python3 tools/configure.py --softap --channel 6

cedarmac_ap_build() {
    idf.py -B build-softap -D SDKCONFIG="$PWD/sdkconfig.softap" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.softap.defaults" "$@"
}
cedarmac_ap_build build
cedarmac_ap_build -p /dev/ttyUSB0 -b 115200 flash
```

Enter a new AP name and a separate passphrase when prompted. The tool accepts
1–32 printable UTF-8 bytes for the SSID and 8–63 printable ASCII characters
for a passphrase. A 64-digit hexadecimal PSK also works. The prompts disable
echo. Entering the name at the prompt keeps it out of shell history.

The [configuration tool](../tools/configure.py) stores the AP name, channel
and 32-byte key in the owner-only file `softap.local.h`. It leaves
`wifi.local.h` alone. **Keep both files, build trees and firmware images
private.** The key is sufficient to join the network and can be recovered
from unencrypted flash. A WPA2 AP build with no AP profile fails. It never
borrows the station profile or silently starts an open network.

The shell function selects [SoftAP defaults](../sdkconfig.softap.defaults),
an independent `sdkconfig.softap` and a separate build directory. Use the
same function for each AP command, including `cedarmac_ap_build menuconfig`.
After changing the SSID, channel or key, rerun the configuration tool with
`--softap`, then rebuild and flash the AP.

## Settings

Open **Component config → CedarMAC Wi-Fi** in menuconfig. The supplied AP defaults set
`CONFIG_CEDARMAC_SOFTAP=y`. Ordinary station builds leave it disabled.

| Setting | Default | Behavior |
| --- | --- | --- |
| `--channel` | 6 | Use a permitted channel from 1 through 11. |
| `CONFIG_CEDARMAC_AP_CLIENTS` | 4 | Limit the AP to 1–4 simultaneous clients. |
| `CONFIG_CEDARMAC_AP_WMM` | On | Offer Wi-Fi Multimedia (WMM) and use QoS data with clients that opt in. |
| `CONFIG_CEDARMAC_AP_UAPSD` | Off | [Deliver queued QoS traffic](#u-apsd) in response to a sleeping client's trigger. |
| `CONFIG_CEDARMAC_AP_HT20` | On with WMM | Offer single-stream 802.11n on the primary 20 MHz channel. |
| `CONFIG_CEDARMAC_AP_HT40` | Off | [Allow 40 MHz operation](#ht40) with a secondary channel in the permitted range. |
| `CONFIG_CEDARMAC_AP_TX_AMPDU` | Off | [Send queued downlink pairs](#sending-a-mpdus) to awake HT clients. |
| `CONFIG_CEDARMAC_AP_RX_AMPDU` | Off | [Receive aggregates](#receiving-a-mpdus) on up to three client and priority pairs. |
| `CONFIG_CEDARMAC_AP_PAGE` | On | Serve one static page at the AP address on port 80. Disable it for a DHCP-only connectivity check. |
| `CONFIG_CEDARMAC_AP_HIDDEN` | Off | Omit the name from beacons and respond only to probes for the exact name. |
| `CONFIG_CEDARMAC_AP_OPEN` | Off | For isolated tests only. Anyone in range can join and traffic is unencrypted. |
| `CONFIG_CEDARMAC_AP_MULTICAST_UNICAST` | Off | [Send IP multicast as individual unicast frames](#multicast-to-unicast) to each online client. |
| `CONFIG_CEDARMAC_AP_RELAY` | Off | Allow local forwarding on a trusted AP. See [client isolation](#client-isolation) for the difference between API and standalone builds. |

With the open option enabled, `CONFIG_CEDARMAC_AP_SSID` and
`CONFIG_CEDARMAC_AP_CHANNEL` select the public test name and channel.
The build ignores any private AP profile. With a hidden AP, enter the name
manually on the client. Directed probes, responses and association traffic
can reveal the name on the air. Hiding it adds no access control.

## Two virtual SoftAP networks

One ESP32 radio can advertise **two SSIDs at once** with
`CONFIG_CEDARMAC_VIRTUAL_AP=y` in the [ESP-IDF API build](api.md).
In the [hardware test](#openwrt-and-the-stock-esp32), an OpenWrt client
joined one SSID while a stock ESP32 stayed connected to the other.
The option defaults to off. Each network has its own BSSID, credentials,
client table, DHCP leases, power-save queues and group keys. Both share
the radio, one 20 MHz channel, one beacon interval and the AP transmit
queue. The second BSSID uses the station MAC address and receiver.
**Both receivers are occupied.** Use [APSTA](#simultaneous-station-and-ap)
when you need an upstream Wi-Fi connection.

### Run the WPA2 example

From the repository root with ESP-IDF active, choose a permitted channel
and enter two different names and two private passphrases at the prompts.

```sh
umask 077
python3 tools/configure.py --dual-softap --channel 6
cedarmac_dual_build() {
    idf.py -B build-dual -D SDKCONFIG="$PWD/sdkconfig.dual" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.virtual-ap.defaults" \
        -D CEDARMAC_IDF_APP="$PWD/main/virtual_ap_example.c" "$@"
}
cedarmac_dual_build build
cedarmac_dual_build -p /dev/ttyUSB0 flash monitor
```

The [example](../main/virtual_ap_example.c) accepts two clients on
each network. Join either SSID and ping its gateway. The serial monitor
reports which AP issued a lease. The example runs DHCP and responds to
ping. It has no web page or Internet uplink.

| Network | Default gateway | ESP-NETIF | DTIM in the example |
| --- | --- | --- | --- |
| Primary | `192.168.4.1/24` | Default Wi-Fi AP | Every beacon |
| Second | `192.168.5.1/24` | `CEDARMAC_VIRTUAL_AP_IFKEY` | Every third beacon |

The configuration tool writes `dual-softap.local.h` with owner-only
permissions after both profiles validate. Existing station and single-AP
profiles stay intact. **Keep the header, build directory and firmware
private.** The derived keys in this example are sufficient to join.

### Configure an application

Initialize ESP-NETIF, the event loop, the primary Wi-Fi AP interface
and Wi-Fi as in the example. Supply two zero-initialized `wifi_config_t`
profiles with distinct SSIDs. Set the channel on the primary. Zero
channel and beacon interval on the second inherit the primary values.
Explicit values must match. Set the desired DTIM period, hidden flag,
client limit and group renewal interval separately.

```c
ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &first));
ESP_ERROR_CHECK(cedarmac_ap_set_virtual(&second));
ESP_ERROR_CHECK(esp_wifi_start());
esp_netif_t *other = esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY);
```

- The second interface belongs to CedarMAC and exists only while Wi-Fi
  runs. Get a fresh handle after each start. Check `esp_netif` in
  `IP_EVENT_ASSIGNED_IP_TO_CLIENT` to identify the issuing interface.
  Standard Wi-Fi AP client events, list and deauthentication calls refer
  to the primary. Use `cedarmac_ap_get_virtual_sta_list(&list)` and
  `cedarmac_ap_deauth_virtual_sta(mac)` for the second. Pass `NULL` to
  disconnect all clients on that SSID. With `CONFIG_CEDARMAC_AP_STATS`,
  `cedarmac_ap_get_virtual_peer_stats(mac, &stats)` reads one client's
  counters. Association IDs can repeat across networks.
- Track IPv4 leases by interface and MAC address. The
  [client address helper](api.md#softap-client-addresses) uses `WIFI_AP_DEF`.
  To query DHCP leases or the ARP cache on the second network, pass
  `other` from the example above to the ESP-NETIF lookup functions.
- The first valid call allocates the second profile. If it returns
  `ESP_ERR_NO_MEM`, the primary AP remains usable. Replacing the profile
  reuses its allocation. Stop Wi-Fi and call `cedarmac_ap_set_virtual(NULL)`
  to wipe and free the profile before changing the primary profile, key
  split or Wi-Fi mode. Deinitialization and restore also clear the profile.
  Live channel changes are unavailable.
- A zero client limit selects one on the second network. With the
  [default key split](api.md#sharing-pairwise-keys), two protected networks
  can reserve four clients plus one, three plus two, or two plus two as in
  the example. The first protected client on the second network takes
  the station key slot. Additional clients use the shared AP pool.
  The driver rejects reservations that exceed the available slots.
- The second subnet is fixed at `192.168.5.0/24`. A custom primary subnet
  must be disjoint. Configure its address before starting and keep both
  addresses stable while running. The [frame filter](../components/cedarmac/virtual_ap.c)
  passes local IPv4 and ARP traffic on each interface. It excludes IPv6,
  inter-network forwarding and access to the other gateway. A service
  listening on all local addresses can still serve **both** networks.
  Bind to a specific address to restrict a service to one.

### Check both SSIDs on hardware

Use two original ESP32 boards. Follow the [two-board setup](api.md#two-board-wi-fi-test)
for the stock reference and the serial ports. The commands below replace
the firmware on both boards. Use a fresh configuration for the CedarMAC
board. The test generates temporary credentials and needs no profile file.

```sh
idf.py -B build-pair-dual -D SDKCONFIG="$PWD/sdkconfig.pair-dual" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.pair.defaults;sdkconfig.virtual-ap.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/wifi_pair.c" -p /dev/ttyUSB0 build flash
cedarmac_reference_build -p /dev/ttyUSB1 build flash
python3 tests/virtual_ap.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --channel 6
```

The stock station finds both BSSIDs by name and checks 32 beacons before
joining each network in turn. At 100 TU the target gap is 51.2 ms.
The receiver compares the difference between the two transmitted clocks
with elapsed time between callbacks. A delay on the air shifts both.
At least 27 of 31 adjacent samples must alternate and agree within 1 ms.
A majority of each network's beacons and of the alternating gaps must
also arrive within 4 ms of target. On a quiet channel add `--strict-timing`
to require 28/32 timely beacons and 24/31 timely gaps.

### Use an OpenWrt AP as the second client

Use a lab AP reachable over Ethernet with a radio that supports a
managed station alongside its existing AP. Choose the radio and its
current channel from `iw dev` on OpenWrt. This example assumes `phy1`
on channel 1. SSH needs a known host key, noninteractive login and
permission to create a network interface.

```sh
python3 tests/virtual_ap.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 \
    --channel 1 --openwrt-ssh root@lab-ap --openwrt-phy phy1 --joins 10
```

The [OpenWrt helper](../tests/openwrt_client.sh) uses `iw`,
`wpa_supplicant`, `udhcpc`, `ip` and BusyBox `ping`. It checks the
channel and both subnets, creates a temporary station, and limits
association to the test channel. It applies only the leased address
and connected subnet. It leaves UCI, bridges, DNS and the default
route alone. The SSH session owns the station and its temporary files.
The computer running the serial test needs no Wi-Fi adapter.

The clients swap networks after a dual AP restart. `--joins` repeats
the second client's DHCP and simultaneous ping checks on each SSID
while the stock ESP32 stays connected. The ESP32 checks the source and
sequence of eight UDP broadcasts. OpenWrt reports interface frame and
byte counts during the test. Those counts alone cannot identify UDP
payloads.

Alternatively, `--wifi-device wlan0` uses an idle local NetworkManager
interface and the Python D-Bus bindings. It checks the subnets, creates
a temporary connection without a default route and checks the eight
numbered broadcasts on both clients. With either second client, add
`--rekey` to check the original associations through a 60-second group
key change and `--second-pair` to join both clients to the second BSSID.
The rekey check requires `CONFIG_CEDARMAC_AP_STATS=y` on the CedarMAC
board, as in `sdkconfig.pair.defaults`.

### Results on the original ESP32

Two M5StickC Plus2 boards ran the CedarMAC test and the stock ESP-IDF
v6.1.1 station. The AP firmware from `2259317` used the settings above with
`CONFIG_CEDARMAC_AP_RX_AMPDU` and `CONFIG_CEDARMAC_AP_TX_AMPDU` enabled.
The stock station joined each WPA2 network in turn on channels 1, 6
and 11. In simultaneous tests, a Linux ath12k client joined the opposite
SSID. Successful runs on each channel put both clients on the correct
DHCP subnets and delivered all eight broadcast datagrams to each client.
The ESP32 received ping replies from its own gateway and zero of three
from the other gateway in each direction. Disconnecting the second
AP's client left the primary reachable. Both APs restarted from RAM
and the primary also started alone after profile removal.

On channel 1 both group key generations advanced with the original
associations intact. Both clients still received 8/8 broadcasts. The
same two clients also joined the second SSID together, exercising
the station key slot and one additional pairwise entry.

| Channel | Clock offsets within 1 ms | Beacons within 4 ms | Gaps within 4 ms |
| --- | --- | --- | --- |
| 1 | 62/62 | 64/64 | 62/62 |
| 6 | 62/62 | 54/64 | 54/62 |
| 11 | 62/62 | 64/64 | 62/62 |

Each row combines two samples before association. Channels 1 and 11
passed the strict timing test. Channel 6 showed more jitter and missed
the quiet-channel threshold on some runs.

The ath12k adapter had no antenna. On some attempts it associated with
the second SSID but timed out waiting for DHCP, including with AP
aggregation disabled. In one trace the AP received five DHCP discoveries
and sent five offers with link-layer acknowledgments. No DHCP request
followed. The cause is unresolved.

#### OpenWrt and the stock ESP32

The [OpenWrt AP](openwrt.md#test-setup) kept its AP service on channel 1
and added a temporary station. With CedarMAC AP aggregation disabled,
the station completed ten consecutive joins on each SSID in one run.
All 20 DHCP checks and all 120 OpenWrt gateway pings passed. The stock
ESP32 stayed reachable on the opposite network across those joins.
In an earlier trial OpenWrt received four of five ping replies on the
primary while the ESP32 disconnected from the second SSID.

With AP RX and TX aggregation enabled, both networks renewed their
group keys after 60 seconds. OpenWrt and the stock ESP32 kept their
original associations and reached their own gateways after renewal.
Both clients also passed simultaneous pings on the second SSID together.
After the clients swapped SSIDs, one OpenWrt ping check on the second
SSID failed. That run did not record the reply count. A repeat with
the same settings passed renewal, both placements and the final
primary-only restart. The helper now reports partial ping counts.

In a separate test a temporary UDP receiver on OpenWrt bound to the
station interface and port 40713. It counted distinct sequence numbers
from the expected gateway in five batches of eight packets, spaced
225 ms apart. Loss occurred with one and two SSIDs. These short runs
do not establish its cause.

| Advertised SSIDs | OpenWrt client | Stock ESP32 client | Broadcasts received on OpenWrt |
| --- | --- | --- | --- |
| One | Primary | Idle | 36/40 |
| Two | Primary | Idle | 36/40 |
| Two | Primary | Second | 35/40 |
| Two | Second | Primary | 37/40 |

#### Idle memory

**The default build uses no extra idle heap.** The [heap test](../tests/virtual_ap_heap.c)
ran on an M5StickC Plus2 with ESP-IDF v6.1.1 and the API defaults. Across
two boots, all 44 samples matched the build before two-SSID support
(`80efcb9`) for free bytes, largest free block and allocated block count.
The largest free block was 110,592 bytes throughout.

| Idle state after warm-up | Default free bytes | Feature enabled, second SSID unconfigured |
| --- | ---: | ---: |
| Station | 205,376 | 205,368 |
| Single SoftAP | 192,356 | 192,348 |
| AP+STA | 192,316 | 192,308 |
| Wi-Fi stopped | 205,472 | 205,464 |

Enabling `CONFIG_CEDARMAC_VIRTUAL_AP` in [the API example](../main/idf_example.c)
added 3,264 bytes to the firmware image, 8 bytes of static DRAM and
48 bytes of IRAM. The 8-byte difference above comes from static storage.
No second profile or interface is allocated until requested.

- Configuring the second SSID consumed **388 bytes** in one heap block.
  Replacing the profile reused the block.
- Running both WPA2 networks without clients left 178,028–178,040 bytes
  free. This used about **14 KiB more** than one AP, including the saved
  profile. Queued traffic and connected clients need additional memory.
- Each of ten stops and four failed starts returned to 205,076 bytes
  free with the saved profile. Clearing the profile restored 205,464 bytes.

The test generates temporary credentials in RAM. Use an isolated board
where channel 1 is permitted. Run each build separately, waiting
for `IDLE DONE` before exiting the monitor. The enabled build deliberately
tests two rejected starts with overlapping subnets.

```sh
cedarmac_heap_test() {
    idf.py -B "build-heap-$1" -D SDKCONFIG="$PWD/sdkconfig.heap-$1" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults$2" \
        -D CEDARMAC_IDF_APP="$PWD/tests/virtual_ap_heap.c" \
        -p /dev/ttyUSB0 build flash monitor
}
cedarmac_heap_test default ""
cedarmac_heap_test enabled ";sdkconfig.virtual-ap.defaults"
```

Each `IDLE` line reports the phase, free bytes, largest free block,
minimum free bytes since boot and live block count for internal 8-bit
heap. The test samples 350 ms after start and 100 ms after stop.
The minimum includes transient activity and can vary between runs.

#### Authentication modes

The [WPA2 example](../main/virtual_ap_example.c) also ran on the Plus2.
The stock station joined each network, received a lease and reached
only its own gateway.

In a variant of the example, the primary used WPA3-SAE with H2E and
mandatory PMF while the second used WPA2-PSK. The stock ESP32 alternated
between the networks twice. It obtained four DHCP leases, received 40/40
ping replies from its own gateways and 0/12 from the other gateways.
On channel 1, OpenWrt stayed on WPA2 through two WPA3 joins and
disconnects by the stock ESP32. Each client received 20/20 replies
from its own gateway. The ESP32 received 0/6 from the WPA2 gateway.

## Client isolation

Each station can reach AP services such as DHCP. By default CedarMAC
never relays traffic from one station to another. This applies to
unicast, broadcast, multicast and individual A-MSDU subframes. The AP
can still receive group traffic and originate its own replies.

In the [Wi-Fi API](api.md), set the policy after configuring the AP
and before starting Wi-Fi. Both AP and APSTA support it.

```c
bool isolated;
ESP_ERROR_CHECK(cedarmac_ap_set_isolation(true));
ESP_ERROR_CHECK(cedarmac_ap_get_isolation(&isolated));
```

The getter also works while running. Changing the policy while Wi-Fi
is started returns `ESP_ERR_WIFI_NOT_STOPPED`. Stop and start preserve
the setting. Replacing the AP profile restores isolation.

For a trusted network that needs local client-to-client traffic, enable
`CONFIG_CEDARMAC_AP_RELAY`. API applications must then call
`cedarmac_ap_set_isolation(false)` before starting. With the option off,
that call returns `ESP_ERR_NOT_SUPPORTED`. In fixed SoftAP and APSTA
examples, enabling the build option directly enables forwarding.

Forwarding stays within the BSS. The AP validates the source and all
subframes first. It queues unicast for the receiving station, preserves
the sender address and uses the receiver's power-save and key state.
By default, group deliveries use the AP group queue. Leaving the BSS removes queued
traffic belonging to the departing station. [IPv4 routing and NAT](#ipv4-routing-and-nat)
work independently of this setting.

Isolation controls the MAC's relay path. An application's own bridging,
routing or proxy code needs its own access policy.

## Multicast to unicast

Set `CONFIG_CEDARMAC_AP_MULTICAST_UNICAST=y` to send one unicast
copy of an IP multicast packet to each online client except the
sender. The receiver address changes while the IP destination and
payload stay intact. On a protected AP, each copy uses that client's
pairwise key. Individual acknowledgements, retries and power-save
buffering apply, including the client's TIM bit. This can help a
sleeping client that misses group traffic at a DTIM.

The option covers untagged IPv4 and IPv6 packets whose Ethernet
address matches their IP multicast group. Broadcast, ARP and other
group traffic keep normal group delivery. The AP does not track
group membership. Every eligible client consumes airtime and queue
space even when only one subscribes. A full queue drops just that
client's copy without resending successful copies. The
[isolation policy](#client-isolation) still controls client-to-client
traffic. AP services receive the original multicast packet once.

## Per-client downlink limits and airtime

For the ESP-IDF API, enable `CONFIG_CEDARMAC_AP_STATS=y` and
`CONFIG_CEDARMAC_AP_AIRTIME=y`. Both are off by default. During an
association, use its current identifier to set a cap. For example, for
an online station with association ID `aid`, set 512 kbit/s with

```c
cedarmac_ap_stats_t stats;
ESP_ERROR_CHECK(cedarmac_ap_get_peer_stats(aid, &stats));
ESP_ERROR_CHECK(cedarmac_ap_set_peer_limit(aid, stats.association, 512));
```

A zero rate removes the limit. A departed or replaced association
returns `ESP_ERR_NOT_FOUND`. Read fresh statistics after an AP restart.
The cap counts accepted Ethernet bytes, including headers, and allows
an initial burst of four full-size Ethernet packets. Excess packets
are dropped at admission. `limit_kbps` and `limited` report the current
cap and the number of drops it caused. Packets already queued stay
queued. The cap applies to local and forwarded unicast, including
[converted multicast copies](#multicast-to-unicast). It excludes
ordinary group frames, management traffic, key exchanges and uplink.

With this option, when multiple clients have queued data in the same
WMM class, the AP serves the client with the least estimated transmit
time. Idle clients cannot accumulate a backlog of unused time. The
scheduler keeps FIFO order per client and class, and still limits how
often higher classes can pass older traffic. `airtime_us` estimates
the duration of transmitted data frames, including PHY preambles,
signal extension and each retry at its selected rate. It excludes
failed DMA launches, contention, interframe gaps and ACKs. This is
a scheduling estimate. Total channel occupancy can be higher.

### Paired downlink tests

Use the [two-board Wi-Fi application](api.md#two-board-wi-fi-test).
On the CedarMAC AP enable `CONFIG_CEDARMAC_AP_MULTICAST_UNICAST=y`
and `CONFIG_CEDARMAC_AP_AIRTIME=y` on top of the pair defaults.
The stock ESP-IDF board acts as the station. Run each case from the
repository root with your two serial ports.

```sh
python tests/wifi_pair.py --case ap-multicast --cedar /dev/ttyACM0 --reference /dev/ttyACM1
python tests/wifi_pair.py --case ap-limit --cedar /dev/ttyACM0 --reference /dev/ttyACM1
```

Two M5StickC Plus2 boards running ESP-IDF v6.1.1 and the driver from
`4045bb6` passed three multicast runs with WPA2, 200 TU beacons and
a listen interval of three. The stock station received all 72 unique
datagrams across the awake, maximum sleep and awake phases. Each
eight-packet phase recorded eight unicast acknowledgements. The sleep
phases recorded four, four and six buffered copies, respectively.

In four rate-limit runs the AP sent 16 datagrams with 1,200-byte
payloads at 100 ms intervals per phase. Each run delivered 16/16
without a limit, 6/16 with an 8 kbit/s cap and 16/16 after removing
it. The AP recorded the other ten packets as limited each time.
The [host test](../tests/softap_test.c) checks sharing over 192 choices
between two continuously backlogged clients with different frame
sizes and a retry. Simultaneous saturated airtime sharing still needs
an independent hardware measurement.

## Simultaneous station and AP

Configure [the station](../README.md#standalone-run) and [the AP](#build-a-private-ap)
with separate names and passphrases. Keep the combined image private.
It contains both profiles. Use an upstream subnet that does not overlap
the AP's `192.168.4.0/24`. Leave forwarding off for this local page test.

```sh
cedarmac_apsta_build() {
    idf.py -B build-apsta -D SDKCONFIG="$PWD/sdkconfig.apsta" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.apsta.defaults" "$@"
}
cedarmac_apsta_build build
cedarmac_apsta_build -p /dev/ttyUSB0 -b 115200 flash
python tests/softap_serial.py --require-station --require-ht
```

The [combined defaults](../sdkconfig.apsta.defaults) select
`CONFIG_CEDARMAC_APSTA`. Choose a startup policy in `cedarmac_apsta_build menuconfig`.

| Policy | Channel and startup | If the upstream AP is unavailable |
| --- | --- | --- |
| Follow station (default) | Join on channels 1–11, then start SoftAP on that primary. The AP profile's channel is ignored. | At first boot the AP waits for a successful join. After that it keeps running while the station retries on the same channel. |
| `CONFIG_CEDARMAC_APSTA_FIXED=y` | Start both roles on the AP profile's channel. This overrides the station channel and scan fallback. | Local clients can join immediately. The station continues trying on that channel. |

For the default policy, select a station channel from 1 through 11 or use
0 for scanning. A preferred channel of 12 or 13 requires scan fallback and
is skipped. Reboot to follow a changed upstream channel. Both policies
keep the PHY awake on a single 20 MHz channel. Station HT40 and modem
sleep are unavailable. WMM and HT20 are negotiated separately for each role.

The station task runs [both state machines](../components/cedarmac/cedarmac.c) on one RX
ring and interrupt. It dispatches received frames using the two receiver
matches. Each role owns a MAC address, network interface, DHCP state and
transmit queue. The [key table](../components/cedarmac_hw/keys.c) keeps
two group key generations per role, the station pairwise key and up to
four client pairwise keys by default. Wi-Fi API builds can [change the
key split](api.md#sharing-pairwise-keys). Station reconnection keeps the AP running
with its existing keys and leases.

Follow the [phone test](#phone-test) for one page visit. The
`--require-station` option requires matching channels, an upstream DHCP
lease before the visit and a successful gateway ping. Omit `--require-ht`
for a legacy phone. With the supplied defaults, clients have access to
the local page only.

## IPv4 routing and NAT

For direct LAN access to one downstream Wi-Fi device, try the
[IPv4 relay example](../examples/ipv4_relay/). The upstream router issues
both DHCP leases and the ESP32 can forward one UDP discovery port.

APSTA keeps the two networks separate by default. CedarMAC honors
[ESP-IDF's lwIP options](https://github.com/espressif/esp-idf/blob/v6.1.1/components/lwip/Kconfig#L259-L270)
in both component and patched SDK builds. Leave IPv6 forwarding off.

**Tested over the air.** A stock ESP-IDF station joined a CedarMAC
M5StickC acting as a WPA2 access point and IPv4 NAT router. The client
obtained a DHCP lease, resolved a DNS name and received 10/10 ping
replies from the upstream gateway. We disconnected and rejoined the
relay’s upstream station while the client stayed associated. The client
kept its address, resolved a different name and received another 10/10
replies. Plain routing with a static return route has software coverage.

| Application | Configure under **Component config → LWIP** |
| --- | --- |
| Local AP services only | Leave `CONFIG_LWIP_IP_FORWARD` off. |
| Route between subnets | Set `CONFIG_LWIP_IP_FORWARD=y`. The upstream router needs a return route to the AP subnet via the station. |
| Share the station address using NAT | Also set `CONFIG_LWIP_IPV4_NAPT=y` and enable translation on the AP interface at runtime. |

With the [ESP-IDF Wi-Fi API](api.md), set the AP channel to match the
upstream network and use different subnets. Once the AP is up and the
station has an IPv4 address, use the handles from `esp_netif_create_default_wifi_sta()`
and `esp_netif_create_default_wifi_ap()`.

```c
ESP_ERROR_CHECK(esp_netif_set_default_netif(sta));
ESP_ERROR_CHECK(esp_netif_napt_enable(ap));
```

Espressif's [softap_sta example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/softap_sta)
already sets both options, enables NAT and supplies DNS to AP clients.
Use test credentials because the example logs both passwords over serial.

The standalone CedarMAC example leaves NAT inactive. Calling
`esp_netif_napt_disable(ap)` stops translation. IPv4 routing stays enabled.

When building with forwarding enabled and NAPT compiled out, CedarMAC
selects `CONFIG_LWIP_L2_TO_L3_COPY`. This adds one copy per received Wi-Fi
frame so lwIP can prepend the outgoing Ethernet header. With NAPT compiled
in, [ESP-IDF v6.1.1 copies forwarded frames as needed](https://github.com/espressif/esp-lwip/blob/c6f2f878e7b0f86033214b85547d579be43351e3/src/core/ipv4/ip4.c#L409-L427).

<details>
<summary>Reproduce the software forwarding test in QEMU</summary>

From the CedarMAC root with ESP-IDF and QEMU installed, run the
[packet test](../tests/apsta_forward.c) with Espressif's NAT defaults.

```sh
idf.py -B build-napt -D SDKCONFIG="$PWD/sdkconfig.napt" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;$IDF_PATH/examples/wifi/softap_sta/sdkconfig.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/apsta_forward.c" build qemu --qemu-extra-args="-nic none"
```

Look for `APSTA test complete` and exit with **Ctrl+A**, then **X**.
The test exchanges UDP packets through both CedarMAC queues before,
during and after translation. To check plain routing, use
`idf.py -B build-napt menuconfig` to disable NAT and rerun the command.
Disable IPv4 forwarding too to verify isolation in both directions.

</details>

### Relay management and OTA

The relay has its own DHCP lease on the upstream LAN. Read
`event->ip_info.ip` from the `ip_event_got_ip_t` in
`IP_EVENT_STA_GOT_IP`, or call `esp_netif_get_ip_info(sta, &info)`.
Use the station MAC for a DHCP reservation. The SoftAP address is the
gateway for downstream clients. NAT does not put those clients on the
upstream subnet or forward LAN discovery broadcasts.

In a separate test, a second ESP32 on the upstream LAN reached the
relay’s station address on 5/5 pings and sent it 64 KiB over TCP.
No port mapping was needed to reach the relay itself.

An application can use [ESP-IDF HTTPS OTA](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/esp_https_ota.html)
over the station link. Install an [OTA partition table and bootloader with rollback](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/ota.html)
when first flashing over USB. The standalone example has no updater.
Provision the Wi-Fi profile across boots and confirm the new image
only after checking the connection and required services. Forwarding
pauses while the relay reboots.

On two isolated M5StickCs, the APSTA test application fetched an
833,200-byte image over verified HTTPS from the other board. The 4 MiB
relay had two 1,700 KiB app slots. A reset before confirmation restored
the previous image. A second update passed its station, SoftAP and
gateway checks, confirmed the image and booted it again. The test
controller supplied disposable Wi-Fi settings over USB at each boot.

## Phone test

Close any serial monitor. With the local page enabled, start the checker
before connecting the phone. It resets the ESP32 and waits up to 180 seconds.

```sh
python tests/softap_serial.py -p /dev/ttyUSB0 --security wpa2 --reconnect
```

1. After **AP ready**, join the new network and accept the no-internet warning.
2. Open [http://192.168.4.1/](http://192.168.4.1/) over Wi-Fi. Use HTTP.
   The page should show **CedarMAC connected**.
3. Disconnect, reconnect, and reload the page. A second page request on
   the first association does not count as a reconnect.

The [checker](../tests/softap_serial.py) verifies AP startup, beacon activity,
association, authorization, DHCP and a served page. A client may reuse its
lease after reconnecting. The test assumes one client and prints only
milestones. Use `--security open` for an explicit open test or omit
`--reconnect` for a single visit. With the page disabled, check the DHCP
lease on the client and ping `192.168.4.1` directly.

To return to the existing station profile and build directory, run
`idf.py -p /dev/ttyUSB0 -b 115200 flash` from the project root.

## How it works

- [The radio task](../components/cedarmac/softap_radio.c) uses the ESP32 SoftAP MAC
  address for the receiver and BSSID filters. It connects to the
  [ESP-NETIF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_netif_programming.html)
  AP interface and lwIP DHCP server. [The page](../components/cedarmac/softap_page.c)
  has no administration controls or credential fields.
- [The AP](../components/cedarmac/softap.c) defaults to one beacon every
  100 time units (102.4 ms) and a DTIM in every beacon. It handles probe, authentication,
  association, reassociation and departure frames. A traffic indication
  map advertises buffered frames to sleeping clients. PS-Poll retrieves
  one frame at a time. Unicast queues hold up to four frames per client,
  with a separate four-frame group queue.
  When an awake client's queue fills, the next packet stays at the head
  of the network queue until space opens. A full queue for a sleeping
  client drops excess traffic so other clients can still receive data.
- [The authenticator](../components/cedarmac_wpa/ap_auth.c) uses the
  hostapd sources shipped in the [pinned Hostap release](guide.md#source-dependency).
  WPA2 clients complete a four-way handshake on the first join.
  WPA3 clients confirm SAE first. The AP keeps pending SAE exchanges
  separate from active clients. A [cached session](api.md#sae-session-caching)
  also requires a new four-way handshake.
  With an optional [mobility domain](api.md#fast-transitions), FT-PSK
  and [FT-SAE](scan.md#ft-sae) clients can receive new keys during
  reassociation. Each client has a
  distinct CCMP pairwise key slot.
  The standalone AP renews the group key hourly. When a client leaves, the AP
  moves renewal forward to within 500 ms for the remaining clients.
  If the last client leaves, the AP renews the key immediately, before
  another client can join.
- Authentication entries expire after 5 seconds without association.
  The handshake has a 12-second timeout. When all slots are taken, a new
  client can replace the oldest entry without association after 500 ms,
  or an unfinished handshake after 2 seconds. Online clients and WPA3
  clients that have confirmed the password keep their slots. Once pending
  SAE exchanges fill half the table, the AP requires an anti-clogging token
  before it computes another one. An online client with no received
  traffic for five minutes releases its slot. The AP keeps its own radio
  awake. Station HT, aggregation, modem sleep and iPerf settings do not
  apply to the AP.
- [Rate control](../components/cedarmac/tx_control.c) keeps a separate retry sequence
  for each client. Legacy unicast payloads start at the fastest advertised
  rate up to 24 Mbit/s. After 32 frames, at least 26 first-attempt ACKs
  move the target up one supported rate, and fewer than 20 move it down.
  Two exhausted frames trigger an earlier step down. Retries use slower
  supported rates down to 1 Mbit/s. Management, EAPOL and group traffic
  stay at 1 Mbit/s. A new association starts with fresh feedback.

The build checks the linker map for the AP, authenticator and local hardware
driver, and rejects Espressif Wi-Fi MAC and supplicant archives. The radio
still uses `libphy.a` and `librtc.a`. To repeat the link check,
run the following command.

```sh
cmake -DSOFTAP=ON -DMAP=build-softap/esp32-wifi-test.map -P cmake/verify_wifi.cmake
```

For a client missing packets after sleep, enable the [per-peer delivery
counters](api.md#per-peer-delivery-counters) in a Wi-Fi API build to
follow its queue, beacon indications, PS-Polls and acknowledgments.

### Stations the AP does not know

After an AP restart, stations may still believe they are connected. When
one sends data, the AP answers with a deauthentication (reason 7, at most
one per 100 ms) so it can join again. An idle station finds out when it
next sends.

ESP-IDF's station can stay stuck without this helping, also with
ESP-IDF's own AP. After the AP was gone for 5 to 8 seconds, the station
stopped receiving replies and reported no disconnect. After 8.6 seconds
or more it recovered. The cause and the shortest affected outage are
[not known yet](../TODO.md#-hardware-validation). An application can
restart Wi-Fi when its traffic stops.

### Traffic priorities

The AP advertises [WMM parameters](../components/cedarmac/wmm.c) in beacons and probe
responses. It confirms WMM in the association response when a client
requests it. Group traffic, key exchanges and clients without WMM keep
legacy framing. Each WMM client has a separate sequence counter for each
traffic identifier (TID).

The AP maps the top three bits of IPv4 or IPv6 traffic class, or the
priority of a VLAN tag, to the [ESP-IDF access categories](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-mac-protocols.html#wi-fi-qos).
Priorities 6 and 7 select voice, 4 and 5 video, 0 and 3 best effort,
and 1 and 2 background. Each class uses its own contention settings.
Ready data frames share one hardware queue. Up to three higher-priority
frames can pass the oldest eligible data frame. By default, the AP sends
one frame per access. Admission control is disabled.

Add `--require-wmm` to the [phone test](#phone-test) to require an
acknowledged QoS transmission before each page visit.

### U-APSD

Enable `CONFIG_CEDARMAC_AP_UAPSD=y` to advertise unscheduled automatic
power save delivery. Each WMM client chooses its trigger and delivery
categories and sets a maximum service period of two, four, six or all
buffered frames. The AP keeps the four-frame queue per client.

A QoS Data or QoS Null trigger with power management set releases
frames only from that client's enabled categories. The last delivery
sets EOSP (end of service period). If the queue is empty, the AP sends
a QoS Null with EOSP. More Data reports whether another trigger can
retrieve additional queued frames. A retried trigger cannot open another
period with the same TID and sequence number.

For mixed categories the TIM advertises legacy traffic. PS-Poll still
fetches one legacy frame. When all categories use U-APSD the TIM also
announces buffered QoS frames. Waking the client releases both kinds.
With AP statistics enabled, `cedarmac_ap_get_peer_stats` reports the
negotiated `uapsd` mask, `uapsd_triggers`, `uapsd_releases` and
`uapsd_nulls` for the association. See the [station tests](sleep.md#u-apsd).

### HT20

Clients that request both WMM and HT can use MCS 0–7 with a short guard
interval when supported. The AP selects a starting rate up to MCS 3
within each client's receive mask. Retries use the long guard interval
and fall back to legacy rates. Non-HT clients can use the same network.
The AP advertises mixed operation while they are associated.

The AP accepts A-MSDUs and verifies each subframe's source and destination
before passing data to lwIP. By default the AP uses individual ACKs
and declines Block ACK requests. Both directions use HT20.

Run the following check with an HT20-capable phone. It requires an
acknowledged QoS frame, acknowledged HT20 transmission and delivered HT20
data from the same client on each association, plus DHCP and both page
visits.

```sh
python tests/softap_serial.py --require-ht --reconnect
```

### HT40

For AP-only operation, enable `CONFIG_CEDARMAC_AP_HT40=y` with WMM and HT.
The standalone demo selects 40 MHz on startup. In the ESP-IDF API,
configure the AP profile and call
`esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW40)` before `esp_wifi_start()`.
The API defaults to 20 MHz. With
[`CONFIG_CEDARMAC_IDF_PREFER_HT40=y`](idf-behavior.md#bandwidth-preference),
an AP with no explicit width starts at 40 MHz when the channel plan allows
it and falls back to 20 MHz otherwise. APSTA uses 20 MHz for both roles.

Use a clear pair of permitted channels. The AP does not survey overlapping
networks. It selects a secondary four channels above primaries 1–7 and
below primaries 8–13, trying the other direction if needed. An explicit
40 MHz request fails at startup if the country or channel range rules it out. While wide,
the AP rejects country changes that exclude either channel, channel
switch announcements and live role changes. Stop the AP to reconfigure it.

Legacy traffic, management frames and traffic for HT20-only clients
remain on the primary. A station declaring 40 MHz intolerance at
association or requesting 20 MHz in a coexistence action narrows the
whole BSS until restart. Check `esp_wifi_get_channel` or
`esp_wifi_get_home_channel` for the active secondary. The configured
bandwidth remains 40 MHz. The [CedarMAC station](ht.md) can follow the
change while keeping the same association.

The following [paired tests](api.md#two-board-wi-fi-test) use the
[two-way aggregation](#sending-a-mpdus) settings, plus the AP option above
and `CONFIG_CEDARMAC_HT40=y` on a CedarMAC station. All use channel 6
and secondary 10. Each run checks the station PHY, the AP channel, and
256 UDP datagrams including full-MTU packets.

| Case | Station | Expected behavior |
| --- | --- | --- |
| `ap-ht40` | CedarMAC on `--cedar` | Both devices use HT40 |
| `ap-ht40-mixed` | CedarMAC on `--cedar` | HT20 station joins the wide AP |
| `ap-ht40-narrow` | CedarMAC on `--cedar` with both HT40 options | Station requests 20 MHz halfway through, AID and DHCP lease survive |
| `ap-ht40-idf` | ESP-IDF on `--reference` | Stock station negotiates HT40 with CedarMAC AP on `--cedar` |

Two M5StickC Plus2 boards running ESP-IDF v6.1.1 delivered all 3,072
datagrams across three runs of each case. The AP logged HT40 data in
both directions with each wide station and HT20 with the narrow one.
The three live changes kept the same station AID and lease. An earlier
stock test intermittently failed the combined channel check despite an
HT40 record. The final test initializes and checks each result separately
and takes a single sample. These tests cover one primary channel on air.
Host tests cover both secondary directions and mixed clients sharing an AP.

### Receiving A-MPDUs

Enable `CONFIG_CEDARMAC_AP_RX_AMPDU=y` with WMM and HT to accept
immediate Block ACK requests. Up to three agreements can coexist across
all clients and priorities. Two clients can use the same TID. A fourth
request is declined until a slot is free. The AP acknowledges individual
frames on that priority. APSTA keeps the station's slots separate.

The AP uses the [same reorder logic](ht.md#receive-path) and
[window limit](ht.md#receive-window-size) as the station. The three
windows together take 936 bytes of the AP allocation with eight frames
per window or 3,240 bytes with 32. Only frames waiting behind gaps need
extra heap copies. The AP verifies integrity before buffering and commits
the packet number on release. Delayed releases preserve the client's latest
sleep indication. Departure and reassociation discard held frames.

On original ESP32 the ESP-IDF v6.1.1 AP used receive control offsets
`0x210`, `0x1f0` and `0x1d0` from the WMAC base. Bit 16 of the upper
peer address word selects the receiver bank. The API and APSTA use bank 1
for the AP, and the standalone AP uses bank 0. In a two-board test with
the wrong bank, the AP delivered the packets and the sender fell back to
individual frames after missing the acknowledgements.

Use the [paired application](api.md#two-board-wi-fi-test). The CedarMAC
AP needs the option above and `CONFIG_CEDARMAC_AP_STATS=y`.

| Test case for `python tests/wifi_pair.py --case` | Boards | Required TIDs |
| --- | --- | --- |
| `ap-ampdu-idf` | CedarMAC AP on `--cedar`, stock ESP-IDF station on `--reference` | 0, 5, 1 |
| `ap-ampdu` | CedarMAC station with [multiple TX agreements](ht.md#multiple-transmit-agreements) on `--cedar`, CedarMAC AP on `--reference` | 0, 5, 6 |

Each case sends four rounds of eight UDP datagrams on each of TIDs
0, 5, 6 and 1. It checks all 128 payload IDs and the AP's active and
delivered TID masks on one association. The CedarMAC station also checks
the matching Block ACKs. Two M5StickC Plus2 boards running ESP-IDF
v6.1.1 with eight-frame AP windows delivered all 384 datagrams over
three runs per station driver. The stock station runs recorded 89, 90
and 89 delivered aggregate members over their respective associations.
The counters include other traffic on the association.

### Sending A-MPDUs

`CONFIG_CEDARMAC_AP_TX_AMPDU=y` enables transmit aggregation independently
of the receive option. After an acknowledged HT unicast, the AP requests
an immediate Block ACK on that priority. It keeps separate state for
each client and TID, with one request outstanding per client. A missing
reply can delay that priority for 200 ms. Explicit refusal or eight
consecutive bursts without a confirmed member stop aggregation on the
affected priority. Other priorities can still use Block ACK.

The AP pairs frames only when the scheduler would already serve the
same awake client and TID twice in a row. It keeps the four-frame
queue per client and allocates one extra 1,600-byte DMA buffer. Each
member keeps its own sequence and CCMP packet number. The AP retries
unconfirmed frames individually in sequence order and discards pending
retries when the association changes. A PS-Poll still releases one frame.

To test both directions, enable both aggregation options and AP
statistics. Each round carries eight datagrams per priority in each
direction. The first two rounds use six-byte payloads. In the last
two, each UDP payload fills a 1,500-byte IPv4 packet. The receiver
checks the packet IDs and all 1,472 payload bytes. Use the [receive test](#receiving-a-mpdus) roles above,
with two receive agreements on the CedarMAC station.

| Paired case | Station | Uplink TIDs | Downlink TIDs |
| --- | --- | --- | --- |
| `ap-ampdu-both-idf` | ESP-IDF v6.1.1 | 0, 5, 1 | 0, 5 |
| `ap-ampdu-both` | CedarMAC | 0, 5, 6 | 0, 5 |

With driver `4ecb49a` the two M5StickC Plus2 boards delivered all
256 small UDP datagrams per run in three runs per station driver.
The AP saw Block ACKs for 52 of 54 aggregate members with the
CedarMAC station and 104 of 144 with the stock station. These
are [association counters](api.md#diagnostics). Individual retries can
complete delivery when a member or acknowledgement is lost.

On the ESP32-S3 and ESP32-C3 this case is too light to be a reliable test.
Pairs form only when two packets are already waiting, and one of four runs
on the ESP32-S3 passed. Under a steady stream of 1,000-byte datagrams an
ESP-IDF station answered 100 of 100 pairs from the ESP32-S3 and 81 of 100
from the ESP32-C3.

A repeat with mixed packet sizes, AP airtime accounting and
multicast conversion enabled delivered all 1,536 datagrams in six
runs. The AP confirmed 102 of 108 aggregate members with CedarMAC
and 126 of 146 with ESP-IDF. The same build passed the
[per-client limit and multicast checks](#per-client-downlink-limits-and-airtime).

## AP timing

Set these `wifi_ap_config_t` fields before starting the API SoftAP.
They apply to APSTA as well. Invalid intervals return `ESP_ERR_INVALID_ARG`.

| Field | Unit | Accepted values | Meaning of zero |
| --- | --- | --- | --- |
| `beacon_interval` | TU, 1,024 µs | 100–60,000 in steps of 100 | 100 TU |
| `dtim_period` | Beacons | 1–10 | Every beacon |
| `gtk_rekey_interval` | Seconds | 60–65,535 | Disable periodic group key renewal |

The TIM advertises unicast queues on every beacon. When a station is
sleeping, group packets wait for a DTIM. The first beacon is a DTIM.
A late beacon advances the countdown by the elapsed beacon intervals.
The AP uses the same interval for probe responses, channel switch
announcements and transition request validity. Long intervals can
exceed a client's scan dwell or inactivity timeout.

Protected APs still renew the group key on departure, including with
periodic renewal disabled. Set `gtk_rekey_interval = 3600` to request
hourly renewal on a new API profile. In the [two-board timing test](#two-client-test)
the first scheduled key change occurred at 60.4 seconds. The
[host tests](../tests/softap_test.c) advance the clock through two
60-second rotations and check missed beacon deadlines, buffered group
delivery and departure with periodic renewal disabled.

## Two-client test

Use the [two-board application](api.md#two-board-wi-fi-test) on two
ESP32s. For the CedarMAC build add `CONFIG_CEDARMAC_AP_RELAY=y` to
the test defaults before first configuration. Keep the paired test's
key split and per-client statistics enabled. Use a Linux computer with
a spare, disconnected NetworkManager Wi-Fi interface, Python 3.10 or
later, pyserial, python-dbus, iproute2 and ping. The test needs an
unused `192.168.4.0/24` subnet. Replace the device names below.

```sh
python3 tests/softap_multi.py --cedar /dev/ttyACM0 --reference /dev/ttyACM1 --wifi-device wlan0
python3 tests/wifi_pair.py --case ap-timing --cedar /dev/ttyACM0 --reference /dev/ttyACM1
```

The first command reserves eight of ten shared keys for ESP-NOW, leaving
two pairwise SoftAP slots. A stock ESP32 joins first. Linux uses a
volatile profile with no default route or DNS change. It joins and
leaves twice per policy. The test uses throwaway names and passwords
and deactivates the Linux profile on exit. It requires the same ESP32
association throughout each policy, both slots in use, successful AP
pings, a buffered downlink with traffic indications, a new group key
after departure and eight unique broadcast datagrams after each change.

On two M5StickC Plus2 boards with ESP-IDF v6.1.1, all four cycles passed
with WPA2-CCMP on channel 6. The Linux client received three of three
AP replies on every check. Pings from Linux to the ESP32 returned 0/3
in each isolated cycle and 3/3 in each forwarding cycle. The remaining
client received all 32 broadcasts following the four departures. This
fills the configured two slots. The default four-client configuration
and larger splits still need simultaneous physical clients.

With `CONFIG_CEDARMAC_AP_MULTICAST_UNICAST=y`, append `--multicast`
to the first command. Each Linux and ESP32 client joins the test IP
group. Two isolated cycles with a Linux ath12k client and the driver
from `d4520ce` delivered 8/8 AP datagrams to each receiver per cycle
and 0/8 between clients. Further attempts intermittently failed
during Linux discovery or DHCP, including the forwarding run.
The multicast forwarding result is from the host test. For a check
independent of Linux use the [paired downlink tests](#paired-downlink-tests).

The second command requires only the boards. At 200 TU and DTIM 3 the
AP counted 249 beacon submissions over the sample, averaging 199.3 TU.
The first periodic key change was observed at 60.4 seconds for a
60-second setting. The client received 8/8 broadcasts awake, 8/8 at
maximum sleep with a listen interval of three beacons and 8/8 awake
after renewal. A listen interval matching the DTIM period does not
measure delivery across skipped DTIMs.

## Verification

The following board tests used an ESP32-PICO-D4 with 4 MB flash, ESP-IDF v6.1.1
and a four-client limit. Standalone WPA2-CCMP tests used channel 6.

| Test | Result |
| --- | --- |
| Visible AP, firmware sources from `4e95e62` | A phone associated twice, received a DHCP lease each time and displayed the page before and after reconnecting. |
| Hidden AP, firmware sources from `6f2e7f6` | A fresh temporary name was absent from ordinary discovery. A directed laptop probe found the AP on channel 6 and reported WPA2. The ESP32 recorded probe responses. |
| WMM and HT20 on the M5StickC | A laptop observed WMM, HT capabilities, a single primary channel and CCMP. A phone joined three times. The ESP32 issued three leases, acknowledged traffic in both directions and served the page on two separate connections. The phone displayed it before and after reconnecting. |
| Simultaneous WPA2 station and WPA2 AP | Both interfaces used channel 11. The station received all three gateway replies and answered 120 of 120 laptop pings. The phone associated twice, received two leases and displayed the local page. |
| [Paired ESP-IDF application](api.md#hardware-results) | An ESP-IDF station joined the hidden CedarMAC AP, received a lease and exchanged pings before and after reconnecting. In APSTA mode one link carried traffic while the other reconnected. |
| [Channel switch announcements](scan.md#channel-switches) | The AP-only application moved associated ESP-IDF and CedarMAC stations from channel 6 to 1 and back. |

The first combined build authorized the phone but failed to deliver
DHCP offers. Five requests reached lwIP and the hardware rejected all
five replies. After [selecting the AP interface for encryption](radio.md),
the board acknowledged HT20 traffic in both directions on both connections
(RX MCS 7, TX MCS 3 with short GI) and served four HTTP requests.
It reported 33 unconfirmed transmissions in 1,689 attempts and three
drops across the full run, including discovery. The serial check passed
with `--require-station --require-ht --reconnect`.

A separate fixed-channel test delayed station discovery for eight seconds
and expired the station link twice in the test firmware. The AP started
before the first join and scheduled 490 beacons in about 50 seconds.
Each recovery included two unanswered management attempts. All three
connections completed WPA2, DHCP and three gateway pings. No phone was
attached in that run. An [in-memory test](../tests/softap_test.c) kept
a protected AP client exchanging unicast and group traffic across four
uplink resets.

In the standalone HT20 run the first acknowledged QoS transmission on each link
used MCS 3 with short GI (28.9 Mbit/s PHY rate). The first delivered
HT frame used MCS 7, 3 and 7 respectively. The board scheduled 978
beacons in about 101 seconds. Across all traffic, 50 of 1,646 completed
attempts ended in an unconfirmed transmission, including failures before
the first phone joined. This counter includes discovery traffic.

**Separate software checks.** We tested the open AP build with a one-client
limit and the page disabled in memory. Run `./tests/run.sh` for the
[station-to-AP host tests](../tests/softap_test.c).
They cover four open clients, simultaneous protected clients, wrong keys,
replay and integrity checks, group key changes after departure, power-save
delivery, mixed 11b/g/n rates, slot reuse and reconnects. See also the
[two-client hardware test](#two-client-test). The [hidden AP case](api.md#hardware-results)
occasionally missed discovery on the first try.
