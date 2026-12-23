# CedarMAC build and test guide

See [Standalone run](../README.md#standalone-run) for prerequisites and setup.
The [hardware tests](../TESTING.md) list the boards, peers and results.
Run these commands from the project root with ESP-IDF active.
The first build downloads the [supplicant sources](#source-dependency).

## Build and run

When upgrading a local checkout, keep `wifi.local.h` and update the driver
options in `sdkconfig` to use the `CONFIG_CEDARMAC_` prefix before running
`idf.py reconfigure`. Check **Component config → CedarMAC Wi-Fi** in `idf.py menuconfig`
to confirm your settings. The application filename remains
`build/esp32-wifi-test.bin`.

### ESP-IDF application

The [passive scan example](api.md#try-a-passive-scan) runs without
credentials and stops Wi-Fi after printing the network count. Use the
[API build](api.md#build-your-own-application) for runtime profiles,
scan records, Wi-Fi events, explicit connect and disconnect, and changing
roles between stop and start. The [inventory](api.md#api-inventory)
lists the supported calls and links to the two-board tests.

### WPA2-Personal

```sh
umask 077
python3 tools/configure.py --security wpa2 --channel 6
idf.py build
python -m serial.tools.list_ports -v
idf.py -p /dev/ttyUSB0 -b 115200 flash monitor
```

Adjust the channel and serial port. The tool prompts privately for the
network name and password so neither goes into shell history. You can still
pass a public test SSID as a positional argument. The SSID is 1–32 UTF-8
bytes. Channel `0` (the default) scans channels 1–11. Set a fixed channel for
faster association or to use channel 12 or 13 where permitted. Flashing writes
the bootloader, partition table and application. Exit the monitor with
**Ctrl+]**.

For faster flashing on the original **M5StickC**, set the flash
and monitor rates separately. ESP-IDF can pass the global baud rate
to the monitor when you omit `--monitor-baud`.

```sh
idf.py -p /dev/ttyUSB0 -b 1500000 flash monitor --monitor-baud 115200
```

Both boards with the M5 Serial Converter passed flash readback and
write verification at 1500000 baud. If flashing fails, try `-b 750000`
or `-b 115200` from
[M5Stack's list of recommended rates](https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/docs/static/pdf/static/en/core/m5stickc.pdf#page=7).
Earlier tests at 921600 and 1000000 baud stalled during flashing.

If the AP changes channel automatically, enable **Scan channels 1 through 11
if the configured channel is quiet** in **Component config → CedarMAC Wi-Fi**. The station
tries the configured channel first. It then cycles through 1–11 and that
channel using the same SSID and security settings. For example, a profile
set to channel 13 also checks 1–11 and skips 12. A link loss retries the
last working channel first. This option is off by default.

The tool prompts privately for an 8–63 character printable ASCII passphrase
or a 64-digit hexadecimal PSK. It derives the 32-byte network key on the host
with PBKDF2-HMAC-SHA1, the SSID and 4096 iterations, or uses the supplied PSK
directly. A configured build reconnects without a serial prompt.

**Keep the derived key private.** Someone with the key can join the network.
The local profile `wifi.local.h` is owner-readable and ignored by Git. The
profile contains the SSID and key. The key is also present in the build
directory, flashed application and any copies of those files. Anyone who
can read unencrypted flash can recover it. Avoid sharing private builds or
build caches. The serial log includes device and IP addresses.

WPA2 is the default. For a legacy test AP, rerun the configuration command
with `--security wpa` and rebuild. The client uses only the selected protocol.
It prefers CCMP and supports TKIP for compatibility. Use WPA2 with CCMP when
available. Legacy WPA and TKIP have weaker security.

For WPA3, use the [RAM-only USB test](api.md#test-a-wpa3-station-over-usb)
or a [station API profile](api.md#wpa3-personal). SAE needs the original
password. The derived key in `wifi.local.h` selects WPA2 on a mixed network.

### Saved station networks

Use `python3 tools/configure.py --append --channel 6` to add a fallback
network. Omit `--channel` to scan 1–11. Each entry has its own name,
Personal security mode, key and channel. The default station stores up
to four in the private file and tries them in order.

- Running the tool without `--append` creates or updates the first entry.
- `python3 tools/configure.py --remove 2` removes the second entry and
  moves later entries up. Keep at least one entry or follow the
  [open network instructions](#open-station-network).
- Rebuild and flash after editing. **Every saved key is readable in
  unencrypted firmware.** Keep older builds and backups private too.

See [fallback and reconnect behavior](scan.md#saved-networks).
The separate [ESP-IDF application](api.md) manages its own RAM
profiles and does not load this file.

### SoftAP

Use a separate network name and passphrase for the ESP32. From the project
root with ESP-IDF active, run the following in Bash.

```sh
umask 077
python3 tools/configure.py --softap --channel 6
cedarmac_ap_build() {
    idf.py -B build-softap -D SDKCONFIG="$PWD/sdkconfig.softap" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.softap.defaults" "$@"
}
cedarmac_ap_build build
cedarmac_ap_build -p /dev/ttyUSB0 -b 115200 flash
python tests/softap_serial.py -p /dev/ttyUSB0 --reconnect
```

Join from a phone, stay connected through the no-internet warning, then
open [http://192.168.4.1/](http://192.168.4.1/). Disconnect, rejoin and
reload the page. The serial check looks for two separate connections.
To restore the station, run `idf.py -p /dev/ttyUSB0 -b 115200 flash`.

The standalone AP uses its own ignored `softap.local.h` and build directory. It excludes
the station profile and requires WPA2-CCMP by default. Keep both builds
private. The AP offers WMM and HT20 with separate rate control per client.
Use `--require-ht` with the serial check to verify both directions.
The AP does not route client traffic to the internet. See [SoftAP settings and tests](softap.md)
for hidden discovery, client limits and the explicit open test mode.

For [simultaneous operation](softap.md#simultaneous-station-and-ap),
select `CONFIG_CEDARMAC_APSTA` in a station build. This uses both local
profiles, a single 20 MHz channel and separate DHCP client and server
interfaces. The AP stays active during station reconnects.

### Monitor

The [receive-only example](monitor.md) uses a separate configuration
and prints cumulative frame counts every five seconds. It omits both
network profiles, the WPA component and the transmit path. The optional
`CONFIG_CEDARMAC_PROMISCUOUS` setting adds the ESP-IDF receive and
filter APIs to a station, AP or combined build. Delivery starts disabled
in those builds.

### ESP-NOW

Use the [two-board test](espnow.md#two-board-test) to check
clear and encrypted unicast between CedarMAC and an ESP-IDF peer.
Add `--wake` for [scheduled reception](espnow.md#scheduled-receive-windows),
`--broadcast` for clear broadcasts or `--offchannel` for
[temporary channel changes](espnow.md#temporary-channels). The standalone
build uses `sdkconfig.espnow.defaults`, takes no Wi-Fi credentials and
waits for the test program over USB. For a networked application,
enable `CONFIG_CEDARMAC_ESPNOW` or use the [Wi-Fi API](api.md#esp-now-through-the-wi-fi-api).

### Channel State Information

Enable `CONFIG_CEDARMAC_CSI` to use the four ESP-IDF CSI calls.
The [two-board CSI test](csi.md#two-board-test) checks the training
fields on encrypted ESP-NOW messages. The callback receives radio
metadata and channel estimates. The test reports only counts and sizes.

### Open station network

Without a local profile, the default target is an open AP named `meshtest`.
Use `idf.py menuconfig` under **Component config → CedarMAC Wi-Fi** to set its SSID or
channel. A private profile overrides those two options. To switch an existing
checkout back to open mode, save the profile locally and rebuild.

```sh
mv -i wifi.local.h wifi.local.h.saved
idf.py build
```

The saved file is also ignored by Git. Move it back to `wifi.local.h` and
rebuild to restore the private profile. Flash after changing modes. Open
networks provide no traffic encryption or authentication of the AP.

### Active and passive scanning

In `idf.py menuconfig`, open **Component config → CedarMAC Wi-Fi** and select **Enable
active scanning before joining** (`CONFIG_CEDARMAC_ACTIVE_SCAN`). Rebuild
and flash. The setting applies to both open and private profiles.

| Mode | What the station sends during discovery | How it joins |
| --- | --- | --- |
| Passive (default) | Nothing | Waits for a matching beacon. |
| Active | A wildcard Probe Request with an empty SSID | Accepts a matching Probe Response or beacon. |
| Active with directed probes | A Probe Request containing the configured SSID | Can discover a hidden AP that returns its name in the response. |

For a hidden AP, also select **Send the configured SSID in probes for a
hidden network** (`CONFIG_CEDARMAC_DIRECTED_SCAN`). **This broadcasts
the name on every probed channel**, even away from that network. Use
a fixed channel with fallback disabled to limit where the name is sent.
All probes use the station's factory MAC address.

CedarMAC sends at most one request per visit to channels 1–11. It schedules
120 ms after a probe when cycling through channels. A fixed-channel
visit lasts 350 ms. Channels 12 and 13 always use passive discovery,
so a hidden AP there cannot be discovered by probing.
The default is to join the first compatible AP. Where several APs share
a name, enable **Select the strongest compatible AP after one scan pass**
(`CONFIG_CEDARMAC_STRONGEST_AP`). This takes longer and lets the station
[compare signal strengths](scan.md#signal-selection) before joining.
For a connected station, [roaming](scan.md#roaming) can search for
a stronger AP when the signal stays weak. The [application API](api.md#request-a-roam)
also accepts one-time requests for a particular BSSID. An
[802.11k neighbor report](scan.md#80211k-neighbor-reports) can
prioritize nearby channels during a survey. With
[802.11v BSS transitions](scan.md#80211v-bss-transitions) enabled,
the station checks candidates suggested by its AP before deciding to move.
On WPA2 and WPA3 CCMP networks, [802.11r fast transitions](scan.md#80211r-fast-bss-transitions)
let it move within one mobility domain without repeating the four-way
handshake. All three roaming extensions are optional.

### Source dependency

The first station or SoftAP build or host test downloads
[wpa_supplicant 2.12.2](https://w1.fi/releases/wpa_supplicant-2.12.2.tar.gz).
This release also contains the hostapd authenticator used by SoftAP.
[prepare_wpa.py](../tools/prepare_wpa.py) verifies its pinned SHA-256 digest
before extracting source files into `.deps/`. Later builds reuse the cache.
For an offline first build, set `CEDARMAC_WPA_ARCHIVE` to the absolute path
of the same release tarball. Standalone ESP-NOW uses the AES routines
from this release. The standalone monitor builds without it.

## Check the station connection

Watch for `Found`, `Authentication` and `Association`. A protected connection
then logs the selected pairwise and group ciphers followed by `keys installed`.
After `Associated, requesting DHCP`, look for `DHCP address` and
`Gateway ping received`. The station uses its factory Wi-Fi address and
the hostname `cedarmac`.

- The `Found` line reports `via beacon` or `via probe response`, the number
  of requests queued and elapsed scan time. If scanning continues, check
  the network name, channel, security mode and hidden network setting.
- `Ignoring protected AP` means an open profile matched a protected network.
  `Ignoring incompatible AP` means the requested Personal mode was unavailable.
- A key negotiation timeout can indicate an incorrect passphrase. Reconfigure
  the exact SSID and key, rebuild and flash.
- If DHCP stalls, check that the AP has a DHCP server. A gateway can block
  ICMP even after assigning an address.

Close the serial monitor before using these checks. Each resets the board
via RTS. The ping check needs at least one reply. Omit `--security` to accept
any mode, or use `open` or `wpa` for another profile.

```sh
python tests/serial_test.py -p /dev/ttyUSB0 --expect beacons
python tests/serial_test.py -p /dev/ttyUSB0 --security wpa2 --expect keys
python tests/serial_test.py -p /dev/ttyUSB0 --security wpa2 --expect ping --timeout 60
```

Use `--expect dhcp` if gateway ping is disabled in menuconfig.

To verify a probe response led to the successful connection, add
`--require-probe`. This stricter check fails if a beacon wins the race,
even when the connection itself works.

```sh
python tests/serial_test.py -p /dev/ttyUSB0 --security wpa2 --require-probe --expect ping
```

### 802.11n

See the [implementation notes and measurements](ht.md) for the
ESP32 DMA layout, rate selection, Block ACK handling and test results.

The default build requests HT20 on open and WPA2-CCMP networks advertising
HT and WMM. It uses one spatial stream, MCS 0–7 and a short guard interval
when supported. Station HT data gets up to six retries using a long
guard interval or a legacy rate. Legacy data gets up to three retries.
The [station WMM queues](ht.md#station-priorities) use VLAN and IP
priority marks, with best effort for unmarked traffic. Management
and EAPOL still use a basic rate. Disable **Enable 802.11n** in
menuconfig for a b/g comparison. WPA, pairwise TKIP and APs without the
required capabilities use b/g automatically.

**Allow 40 MHz operation** is off by default. Enable it only where both
channels are permitted. The station checks the secondary channel in the
beacon or probe response and checks it again in the association response
before switching to the negotiated width.
After a failed 40 MHz association or loss of a wide link, the station
retries on the primary at 20 MHz for one minute. A rejected or unanswered
HT20 association triggers a one-minute b/g fallback with the same security.
The serial log reports the width and guard interval independently for
the first acknowledged transmission and the first delivered HT frame.

```sh
python tests/serial_test.py --security wpa2 --expect ht --timeout 60
```

This resets the board and requires a DHCP lease, an acknowledged HT data
transmission and a delivered unicast HT data frame on the same connection.
The AP chooses the receive rate. An AP that uses legacy rates for all
startup packets may need some additional traffic for this check to pass.

The receiver accepts one immediate Block ACK agreement. It advertises
space for up to eight MPDUs, checks their integrity and releases them to
the network stack in sequence. Disable **Receive A-MPDUs with immediate
Block ACK** to run HT without receive aggregation.

**Aggregate queued data frames for transmission** is optional.
The station negotiates a separate Block ACK agreement for TID 0 in an idle
gap. It groups up to eight queued packets, subject to the peer's window
and space in the transmit buffer. A lone packet goes out immediately.
If no member is acknowledged, the station can retry the burst once.
A partial acknowledgment triggers individual retries for the missing
frames. Repeated misses reduce the rate and eventually end aggregation
for this association.

The [project defaults](../sdkconfig.defaults) select **Optimize for performance**
(`-O2`), increase the lwIP TCP receive window to 23,040 bytes and allow
bursts to queue for the receiver. These queues can hold more packet memory
under load. Existing `sdkconfig` files retain their own values. For
comparable runs, check the compiler and lwIP settings in both builds.

The station can run [receive and transmit functions in IRAM](integration.md#instruction-ram)
independently. Both settings default to on with **Optimize for performance**.
Disable either to free instruction RAM for the application.

### Wi-Fi modem sleep

In `idf.py menuconfig`, open **Component config → CedarMAC Wi-Fi** and select
**Enable Wi-Fi modem sleep**. It defaults to off. Choose a **Modem
sleep policy** and set **Listen interval in AP beacon periods**
(default 10), then rebuild and flash.

- **Minimum** is the default when sleep is enabled. The station wakes
  for each delivery beacon (DTIM) or sooner if its listen interval is
  shorter.
- **Maximum** follows the listen interval even across DTIMs. With
  102.4 ms beacons, ten periods take 1.024 seconds. Incoming unicast
  can wait that long. Skipping DTIMs can lose broadcast and multicast
  packets, including ARP requests.

**Sleep between unsuccessful scans** is enabled by default with modem
sleep. The first scan starts immediately, including after link loss.
After a full pass without a match or a failed join, the station waits
1, 2, 4 and then 8 seconds between attempts. Security retry limits can
extend the wait. Disable this option for continuous scanning. See
[disconnected sleep and recovery tests](sleep.md#sleep-between-scans).

After DHCP, both policies let the AP buffer traffic while the PHY is
off. Local transmissions wake the radio early. The station keeps
its IP address and keys. The driver limits each interval to 512 ms
in minimum mode or 5 seconds in maximum mode.

Applications can call `cedarmac_start_with_listen_interval(10)` in
place of `cedarmac_start()` to override the interval before association.
After startup, `cedarmac_set_power_save()` accepts `CEDARMAC_PS_NONE`,
`CEDARMAC_PS_MIN_MODEM` or `CEDARMAC_PS_MAX_MODEM` without reconnecting.
`cedarmac_set_modem_sleep(false)` selects continuous reception, cancels
any optional scan delay and leaves security retry limits in effect.
`cedarmac_set_modem_sleep(true)` restores the configured policy.

For a WPA2 build with maximum sleep and ten beacons, close the
serial monitor and run this check on Linux.

```sh
python tests/serial_test.py --security wpa2 --expect sleep --sleep-policy max --listen-interval 10
```

The test verifies the reported policy, measured sleep time, buffered
traffic, ten ICMP replies and continued sleep on the same connection.
Use `--sleep-policy min` for minimum sleep or omit both optional flags
for a general sleep check. See the [modem sleep notes](sleep.md)
for the API, counters and comparison with Espressif's driver.

### Dynamic frequency scaling

To lower the CPU clock between radio wakeups, enable **Support for
power management** and **Enable dynamic frequency scaling (DFS) at
startup** in **Component config → Power Management**. Keep modem sleep
enabled. CedarMAC holds the APB bus at 80 MHz while the PHY is active.
With the PHY off and no other locks, the CPU can drop to the crystal
frequency (40 MHz on the M5StickC).

The [DFS test guide](sleep.md#dynamic-frequency-scaling) includes
an opt-in build and a `--require-dfs` check for clock changes during
buffered pings. Regular builds leave profiling off.

### Automatic light sleep

Enable modem sleep, ESP-IDF power management and FreeRTOS tickless
idle, then select **Allow automatic light sleep while associated**.
After DHCP the CPU can sleep between beacons with either policy.
Use the [build profile and hardware
test](sleep.md#automatic-light-sleep) to verify actual CPU sleep.

## Benchmark laptop-to-ESP32 throughput

Use [iPerf 2](https://iperf2.sourceforge.io/iperf-manpage.html) on a laptop
that can reach the station on the same IPv4 subnet. The receiver supports
one ordinary TCP or UDP stream at a time. It was tested with iPerf 2.2.1.
iPerf 3 uses a different protocol.

For a fresh build, enable **Component config → CedarMAC Wi-Fi → Receive iPerf 2 benchmarks**
in `idf.py menuconfig`, then build and flash as above. The option is off by
default. It opens **TCP and UDP port 5001** on the station address for 180
seconds after the first DHCP lease of each boot. Any local subnet peer can
send data during this window. Use a trusted test network. The receiver
discards payloads, reports counters and never initiates a reverse test.

Close the serial monitor, source the ESP-IDF environment and run the laptop
script from this directory. On Debian or Ubuntu the client package is `iperf`.

```sh
. ../esp-idf/export.sh
python tools/benchmark.py -p /dev/ttyUSB0
python tools/benchmark.py --only tcp --seconds 10
python tools/benchmark.py --require ampdu --seconds 5 --repeat 3 --udp-mbps 4 8
python tools/benchmark.py --require both-ampdu --only tcp --seconds 10 --repeat 3
python tools/benchmark.py --only udp --udp-mbps 0.5 1 2 --udp-size 1200
python tools/benchmark.py --seconds 6 --repeat 3 --udp-mbps 1 2 4 6 8 --json > build/benchmark.json
```

Each invocation resets the board via RTS, reads the new DHCP address, waits
for the startup ping test, then launches the iPerf client. The script matches
the ESP32's serial reports to the laptop's source ports. Keep the results
local if the IP and channel are private. `--json` sends the human-readable
table to stderr so stdout can be saved as JSON.

Use `--require ht` for evidence of HT data in both directions. Use
`--require ampdu` to also require at least one delivered A-MPDU member
since association. `--require both-ampdu` additionally checks for a Block
ACK confirming an outgoing member. Enable both aggregation options for
that test. TCP acknowledgements often form bursts while a UDP-only
run may send too few replies. Add `--require-width 20` or `--require-width 40`
to fail a comparison if the station negotiated another width. This checks
the association. Individual frames can still use a narrower channel.
These tests include startup traffic. The last serial
snapshot in `receiver.radio` covers the association and may precede the
last stream by several seconds. The per-stream socket results are separate.

- **RX Mbps** measures bytes delivered to the ESP32 socket in decimal
  megabits per second. TCP runs without a target rate and checks that sender
  and receiver byte counts agree. Its timer runs from first read to EOF.
- **UDP** defaults to 1,200-byte payloads at 1, 2, 4 and 8 Mbps. The board
  measures from the first received datagram through iPerf's final datagram.
  Its sequence window counts unique packets, including the final packet,
  and accepts reordering up to 63 positions. Later arrivals count as lost.
  The script cross-checks packet counts against iPerf's transmitted bytes
  so retries of the final control packet do not inflate the loss figure.
  Jitter is the receiver's smoothed change in transit time at the end of
  the run. Repeats report median throughput and total lost divided by total
  expected packets.
- Results cover the whole path through the AP, radio, CedarMAC and lwIP.
  They depend on signal strength, interference, AP load and packet size.
  If the laptop also uses Wi-Fi, both wireless hops share airtime.

To use iPerf directly, reset the board and replace the example address with
the IP from `BENCH READY`. The board logs TCP bytes and time over serial.
For UDP, use the client’s **Server Report** for receive rate and loss. The
serial output also provides jitter in microseconds.

```sh
iperf -c 192.0.2.42 -p 5001 -t 6 -l 8192 -w 32K -i 1
iperf -c 192.0.2.42 -p 5001 -u -b 1m -l 1200 -t 6 -i 1
```

See the [radio investigation and measurements](radio.md) for the
comparison with Espressif's MAC, the PHY maintenance schedule and the
meaning of the serial TX and retry counters.

## Tests and limits

### Tests on ESP32 boards

For live checks with two ESP32s, run the [radio test](api.md#two-board-radio-test)
for raw transmission and temporary channel changes. The [Wi-Fi tests](api.md#two-board-wi-fi-test)
cover the country plan, transmit power, connected channel visits and roaming.

With **Receive iPerf 2 benchmarks** and both aggregation options enabled,
`python tests/ht_echo.py` resets the board and sends 360 ICMP echo requests
in bursts to its DHCP address. This Linux test uses a datagram ping socket
and requires permission to open one. It checks random payloads up to the
IPv4 MTU, rejects duplicates and verifies bidirectional aggregation. It
reports missing replies and fails on any loss unless you pass an explicit
allowance, for example `--allow-loss 2`. Use `--burst 12` or `--burst 24`
to increase queue pressure from the default six requests per burst while
keeping the same average of 60 requests per second. For a two-minute
test use `python tests/ht_echo.py --burst 24 --count 7200`. The count
must be a multiple of the burst size. The test reads serial status
between bursts and stops if the station disconnects. With maximum modem
sleep it allows one extra listen interval for outstanding replies after
the usual 800 ms wait. It reports late replies separately and never
resends a probe.

Hardware tests on an ESP32-PICO-D4 covered WPA2-Personal and WPA-Personal
on channel 13 with CCMP for both unicast and group traffic. Both modes
obtained a lease and received three of three gateway replies. In the
[SoftAP test](softap.md#verification), a phone joined twice and fetched
the test page on both connections.

### Host tests

Run `./tests/run.sh` on Linux with a C compiler, binutils, development
headers for OpenSSL and zlib, and Python 3. OpenSSL is a host-test dependency.
It provides elliptic curve and big-number operations and generates an
independent encrypted ESP-NOW test frame. The firmware uses
[ESP-IDF's Mbed TLS adapters](../components/cedarmac_ecc) for SAE.

The host tests use lwIP from `IDF_PATH` or `../esp-idf` for DHCP, ARP and ICMP. Another test
runs the real hostapd authenticator and the station in memory, including
wrong keys, missed key replies, the four-way handshake, key renewal,
damaged packets, replays and full-size data frames. FreeBSD's
[IEEE packet vectors](../tests/vectors.h) check CCMP and TKIP. The aggregation
tests exercise encrypted A-MSDUs up to 3,839 bytes, split DMA transfers,
Block ACK negotiation, sequence wrap and gap recovery. The benchmark test
runs the receiver on loopback with known packet gaps, reordering, duplicates
and a retried final packet. The TX tests cover HT rates, per-member
acknowledgements, legacy rates, contention windows, retries across key
changes and beacon-based noise check timing. A memory-backed register bank
exercises ESP32 setup, filtering, key replacement and erasure, transmit
descriptors and completion flags. Management tests cover wildcard and
directed requests, hidden beacons, stale replies, duplicate tags and
reconnects. The data tests exercise every Ethernet length
from 14 to 1,514 bytes in both legacy and QoS frames.
No live AP, private profile or iPerf installation is needed.

SoftAP host tests cover discovery, association, power-save queues, client
limits and WPA2 group key renewal. TKIP has software tests only.
Its hardware path remains experimental.

### Protocol support

Both roles support [WPA3-Personal](api.md#wpa3-personal) and
[protected management frames](api.md#protected-management-frames) in the
ESP-IDF API build. Both roles can also
[fragment and reassemble unicast data](ht.md#fragmentation-and-reassembly).
Enterprise authentication remains unsupported. The station can [transmit paired A-MSDUs](ht.md#transmit-a-msdus)
and checks each received A-MSDU before handing any subframes to lwIP. SoftAP supports legacy, HT20 and [optional HT40](softap.md#ht40) clients together.

## What runs on the board

- [CedarMAC](../components/cedarmac/cedarmac.c) runs the station radio task.
  The [public header](../components/cedarmac/include/cedarmac.h) exposes startup
  and runtime modem sleep control.
- The [ESP-NETIF adapter](../components/cedarmac/net_port.c) connects each role to lwIP.
  It sets the interface address before DHCP starts and queues an owned copy
  of each outgoing Ethernet frame for the radio task.
- The [AP radio task](../components/cedarmac/softap_radio.c) connects the
  [SoftAP state machine](../components/cedarmac/softap.c) to ESP-NETIF, the DHCP server
  and the [WPA2/WPA3 authenticator](../components/cedarmac_wpa/ap_auth.c).
- The [passive radio task](../components/cedarmac/standalone_radio.c) and the networked roles
  share a [filtered receive callback](../components/cedarmac/promiscuous.c) and
  [ESP-IDF packet metadata](../components/cedarmac/rx_info.c).
- The [ESP32 radio driver](../components/cedarmac/esp32_radio.c) starts the PHY, tunes channels,
  handles interrupts and runs PHY maintenance for both roles.
  The [PHY controls](../components/cedarmac/radio_phy.c) hold the APB lock across radio use.
  The [hardware component](../components/cedarmac_hw)
  owns the register layout, filters, Block ACK responder and key slots.
- [Receive DMA](../components/cedarmac/rx_dma.c) decodes packet metadata from bytes and
  returns complete batches of descriptors to the radio. If the receiver
  stalls, [recycling](../components/cedarmac/rx_recycle.c) restarts it. The
  [reorder window](../components/cedarmac/rx_window.c) releases data in sequence.
  [Transmit DMA](../components/cedarmac/tx_dma.c) uses separate control and data queues.
  [Transmit control](../components/cedarmac/tx_control.c) handles rates, retries and ACKs.
- The [station](../components/cedarmac/station.c) manages connection state and Block ACK
  sessions. [Join processing](../components/cedarmac/join.c) checks beacons and responses,
  [HT negotiation](../components/cedarmac/ht.c) handles 802.11n and WMM, and
  [frame handling](../components/cedarmac/dot11.c) bridges Ethernet and 802.11.
- [cedarmac_wpa](../components/cedarmac_wpa) builds the
  [upstream supplicant](https://w1.fi/wpa_supplicant/) and cryptographic
  routines from [selected sources](../components/cedarmac_wpa/sources.txt).
  The client exchanges EAPOL frames, installs the negotiated keys and
  checks integrity and replay counters before delivering data.
  [SAE](../components/cedarmac_wpa/sae_exchange.c) uses hostap and the
  [ESP-IDF Mbed TLS adapters](../components/cedarmac_ecc).
- [components/esp_wifi](../components/esp_wifi/CMakeLists.txt) exposes the
  ESP-IDF declarations and a CedarMAC initializer for API applications.
  [Wi-Fi API calls](../components/cedarmac/idf_wifi.c) submit commands to the
  [radio task](../components/cedarmac/idf_driver.c). The [link check](../cmake/verify_wifi.cmake)
  verifies local driver functions and rejects stock Wi-Fi libraries including
  `libnet80211.a`, `libpp.a`, `libesp_wifi.a` and `libwpa_supplicant.a`.
  Run it separately with
  `cmake -DMAP=build/esp32-wifi-test.map -P cmake/verify_wifi.cmake`.
- ESP-IDF's `esp_phy` uses `libphy.a` and `librtc.a` for radio and clock
  functions. Full PHY calibration runs at boot by default, without saving
  calibration data in NVS.

See [NOTICE.md](../NOTICE.md) for acknowledgments and third-party licenses.
