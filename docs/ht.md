# 802.11n on the original ESP32

This station uses one spatial stream on 2.4 GHz. A fresh configuration
enables HT20, short guard interval and receive aggregation. HT40 and
transmit aggregation are separate options. The device can operate at
different rates and guard intervals in each direction.

The performance tables in these notes cover earlier station builds, before
the standalone CedarMAC driver. They give historical context for the design.
The test commands use the current tools.

## Comparison with the ESP-IDF driver

Both drivers joined the same WPA2-Personal AP at HT20 and HT40 on an
ESP32-PICO-D4. The table distinguishes features enabled in the local
ESP-IDF v6.1.1 reference build from those exercised on the board.

| Feature | ESP-IDF reference | Earlier station |
| --- | --- | --- |
| 802.11n | HT20 and HT40 verified on the board | HT20 and optional HT40 verified, MCS 0–7, short or long guard interval |
| A-MPDU | TX and RX enabled, Block ACK window settings of six in both directions | Up to eight TX agreements with eight frames apiece, two RX agreements with up to 32 frames each. |
| Power saving | Modem sleep available, disabled for the comparison | [Optional modem sleep](sleep.md), disabled for the comparison |
| Authentication | WPA2 tested. WPA3-SAE and Enterprise enabled in the reference configuration. | Open, WPA, WPA2 and [WPA3-Personal](api.md#wpa3-personal). HT on open, WPA2-CCMP and WPA3-CCMP links. |
| Role | Station tested, SoftAP support enabled | Station only |

The Block ACK window limits the number of outstanding frames. It does
not tell us how many frames the sender put in each transmission.

### Matched HT20 check

The ESP-IDF reference ran first, followed by the station at `e1df23f`, on
the same board and channel. Both used [the same app](../main/main.c)
and [receiver](../main/benchmark.c), WPA2, 160 MHz, `-O2`, identical
lwIP receive settings and no power saving. The reference used the
local IDF's `esp_wifi` station, `WIFI_BW20` and `WIFI_PS_NONE`.
`esp_wifi_sta_get_negotiated_phymode` confirmed HT20. The station test
required HT20, a received A-MPDU member and a Block ACK confirming an
outgoing member.

The laptop and station both used Wi-Fi. Each measurement is the median
of three six-second laptop-to-board streams in Mbps. UDP used 1,200-byte
payloads. Loss combines the packet counts across all three runs.

| Firmware | TCP (range) | UDP 8 Mbps / loss | UDP 16 Mbps / loss |
| --- | ---: | ---: | ---: |
| ESP-IDF reference | 8.38 (7.18–9.43) | 8.00 / 0.17% | 15.74 / 1.03% |
| Station at `e1df23f`, RX and TX | 9.50 (7.16–10.33) | 8.00 / 0.01% | 15.70 / 1.44% |

UDP throughput was close and the TCP ranges overlapped. Both builds
obtained DHCP leases and received three gateway ping replies.
The application images occupied 765,552 bytes for the reference and
425,968 bytes for the earlier station. These sizes include differences in enabled
features. The short sequential runs on a shared channel cannot
establish a general speed advantage.

To run the same test on CedarMAC with both aggregation options enabled, use

```sh
python tools/benchmark.py --seconds 6 --repeat 3 --udp-size 1200 --udp-mbps 8 16 --require both-ampdu --require-width 20
```

## Association and fallback

[HT parsing](../components/cedarmac/ht.c) checks HT Capabilities, HT Operation and WMM
Parameters in both the beacon and association response. The AP's receive
MCS mask constrains local transmissions. The station uses the AP's
AIFSN and contention window for each [access category](#station-priorities). Management and EAPOL use a basic rate.
The HT path requires an open network or WPA2/WPA3 with pairwise CCMP.

Initial unprotected EAPOL-Key replies use their own MAC retry counter.
The radio keeps the control slot ahead of DHCP and reuses the identical
key payload and sequence number for up to three retries. A later EAPOL
exchange or disconnection invalidates the retry. Protected rekey messages
remain under the supplicant's control. The periodic `key retries` counter
is included in the total retry count.

An association starts on the primary channel. HT40 also requires a
permitted secondary channel four channel numbers above or below it.
In the ESP-IDF API, enable `CONFIG_CEDARMAC_HT40` and select
`WIFI_BW40` before connecting or opt into the
[40 MHz preference](idf-behavior.md#bandwidth-preference).
The ESP32 PHY uses the center channel and a sideband code. With an
explicitly configured primary, the software range is 1–13. On any
primary found through automatic or fallback scanning, both channels
must be in 1–11. Check local rules before enabling 40 MHz.
When the AP drops its secondary channel while keeping the primary,
the station pauses traffic, drains the radio, tunes to 20 MHz and
waits for a confirming beacon. It keeps the association and keys.
A different secondary, loss of a required guard interval or a reduced
MCS set still causes a rejoin. A failed wide association or a lost
wide link holds the next attempt at 20 MHz for a minute. Failure of an
HT20 association gives b/g a chance for a minute. The security profile
stays the same.

[Rate selection](../components/cedarmac/tx_control.c) initially targets MCS 3. It steps
through the supported MCS set based on first-attempt ACKs in groups of
32 frames, and reduces the rate early after two exhausted frames.
Short GI applies to the first attempt when both ends support it for
the selected width. Retries use long GI or a legacy rate. Station
data that starts at an HT rate gets up to six retries. The second
through fourth use the negotiated legacy fallback, typically 6 Mbps.
Where that fallback is 6 Mbps and the basic rate is 1 Mbps, frames of
at least 1,024 bytes also use 6 Mbps on the fifth retry. Other frames
use the basic rate then. The last attempt always uses the basic rate.
Legacy data keeps its three retries. The `data rate` log shows the
current first-attempt PHY rate in Mbps.
The laptop measures application payload delivered per second.

### Station priorities

`CONFIG_CEDARMAC_STA_WMM` enables four [software queues](../components/cedarmac/traffic.c)
on an HT link. The station uses the outer VLAN priority code point or
the top three bits of the IPv4 or IPv6 traffic class as the QoS TID.
Unmarked traffic uses TID 0. The AP can update its contention parameters
in beacons. If a category requires admission or its contention window
does not fit the ESP32, the station sends new traffic on TID 0 instead.
Unusable best-effort parameters prevent HT negotiation.

| Traffic | TIDs | Frames per round with all four queues backlogged |
| --- | --- | ---: |
| Voice | 6, 7 | 8 |
| Video | 4, 5 | 4 |
| Best effort | 0, 3 | 2 |
| Background | 1, 2 | 1 |

The radio serves the highest eligible category first and preserves arrival
order within each category. A new round starts when no backlogged queue
has credit left. This limits starvation by packet count. Frame sizes,
retries and contention still affect airtime and latency. All four queues
share 16 slots with the submission queue. The scheduler chooses a frame
before assigning a packet number. An aggregate stops at a change of TID.
Retries complete before the next batch. The ESP32 still uses a single
hardware data slot and makes one transmission per channel access.

Disable the setting to keep one FIFO and TID 0 on HT links. Legacy
traffic, EAPOL and management frames retain their original treatment.

Run the [paired test](api.md#two-board-wi-fi-test) with
`python tests/wifi_pair.py --case wmm`. The station sends four bursts
of eight UDP datagrams marked with all eight IPv4 precedences. A
test-only wrapper checks the QoS fields of the encapsulated frames.
The ESP-IDF AP independently checks the eight payload IDs in each
burst. Two consecutive runs on M5StickC Plus2 boards with ESP-IDF
v6.1.1 and the scheduler in `97c5407` returned 64/64 across all TIDs.
The HT20 station included DFS and the AP used the burst defaults.

[Host tests](../tests/traffic_test.c) check ordering with all queues
backlogged. The separate [software forwarding test](softap.md#ipv4-routing-and-nat)
fills, stages and drains all 16 slots three times in QEMU. It checks
that the radio task never blocks waiting for a 17th slot, including
with IPv4 routing and NAT enabled. Wi-Fi stays off for that test.

## Receive path

* [DMA collection](../components/cedarmac/rx_dma.c) follows the original ESP32's EOF bit
  across ten 3,136-byte slots. Two full-sized Ethernet frames fit in one
  slot. A maximum-size aggregate with CSI can span three. Each completion is
  read in place. At the end of the ring, the driver copies only the
  wrapped bytes into space reserved after the last slot. The first 24
  bytes of metadata are common. Each member has a separate length and
  status word. The parser checks all boundaries against the actual DMA
  length before delivery and skips members with receive errors.
* [Block ACK](../components/cedarmac_hw/wmac.c) uses one station receive slot
  by default and optionally a second slot. The [SoftAP receiver](softap.md#receiving-a-mpdus)
  has three separate slots. [The station](../components/cedarmac/station.c)
  negotiates up to 32 outstanding MPDUs per TID. Its [reorder window](../components/cedarmac/rx_window.c)
  copies only frames received ahead of a gap, handles sequence wrap and
  advances when the sender moves the window or requests a Block ACK.
  A gap can wait up to 100 ms for a delayed retry. In-order traffic
  goes straight through. If the agreement expires or is replaced sooner,
  buffered frames pass through the usual ordered delivery checks first.
* The [CCMP path](../components/cedarmac_wpa/protect.c) checks integrity
  before buffering and commits replay counters per TID on ordered release.
  A new key exchange invalidates buffered plaintext and pending retries.
  The receiver validates every A-MSDU subframe before handing the first
  one to lwIP. A-MSDU receive tests use generated frames up to 3,839 bytes.

### Two receive agreements

Enable `CONFIG_CEDARMAC_RX_BA_MULTI=y` alongside RX A-MPDU for two
station receive agreements on different TIDs. An ESP-IDF v6.1.1
reference station used the control words at offsets `0x250` and
`0x230` from the Wi-Fi MAC base. On separate connections TID 0
occupied the first slot and TID 5 or 1 used the second. Each has
its own peer, TID, starting sequence and 64-bit hardware bitmap.
The software caps the negotiated window below that hardware limit.

A third TID receives a refusal while both slots are busy. A retry
reuses the original slot, even if an earlier slot has become free.
Expiry or DELBA releases only that TID's queued frames. Sleep and
roaming wait for **both** reorder queues. The
[host tests](../tests/aggregation_test.c) cover independent ordering,
gap release, retry, expiry, slot reuse and shutdown.

In the paired API build, enabling the second slot with eight frames
increased static data by 624 bytes, 312 in the station and 312 in the
scan receiver. Going from eight to 32 frames with both slots enabled
added another 3,072 bytes. Budget separately for out-of-order payloads.

For the [paired Wi-Fi test](api.md#two-board-wi-fi-test), enable this
option and [multiple transmit agreements](#multiple-transmit-agreements)
on the station and use the [burst defaults](../tests/espnow_peer/sdkconfig.burst.defaults)
on the stock AP. Run `python tests/wifi_pair.py --case multi-ba-both`.
Each of four rounds carries eight UDP datagrams per TID in each
direction on TIDs 0, 5, 6 and 1. The runner checks the received
payload IDs and the station's [agreement masks](api.md#diagnostics)
on one association.

Two M5StickC Plus2 boards with ESP-IDF v6.1.1, station driver
`e633390`, DFS and AP relay compiled in returned all 768 datagrams
over three runs with eight-frame windows. A fourth run with
32-frame windows and TX A-MSDU enabled returned all 256. It also
passed the [480-echo sleep test](sleep.md#paired-ht20-burst-test). In each
case the station confirmed aggregate transmissions on TIDs 0, 5
and 6 and delivered aggregate members on TIDs 0 and 5.

### Receive window size

With `CONFIG_CEDARMAC_RX_AMPDU`, choose `CONFIG_CEDARMAC_RX_BA_8`
(default), `CONFIG_CEDARMAC_RX_BA_16` or `CONFIG_CEDARMAC_RX_BA_32`.
The station caps the peer's requested window at that limit. The
`rx_ba_window` traffic statistic gives the largest active window or zero
when there is no agreement. The station TX queue stays at 16 entries.

On ESP32 each slot uses 32 bytes of metadata. The API build reserves
one array per agreement in the station and another in the scan receiver.
Each active agreement can hold heap copies of up to `window - 1`
out-of-order frames. For example, 31 frames of 1,536 bytes occupy 47,616 bytes before
allocator overhead. Larger frames cost more. Watch `rx_nomem` and
`rx_skipped` on a busy channel. The former counts allocations that
failed while buffering out-of-order frames or converting received
MSDUs to Ethernet frames before handing them to ESP-NETIF.
Host tests fill all the out-of-order
slots across sequence wrap, then check ordered delivery, gap expiry,
Block ACK Request advancement and shutdown.

Two M5StickC Plus2 boards ran the [paired HT20 test](sleep.md#paired-ht20-burst-test)
with the station from `8081133` and the ESP-IDF v6.1.1 AP built with
`CONFIG_ESP_WIFI_TX_BA_WIN=32` in addition to its burst defaults.
Use `--case ht-burst --rx-window 16`, substituting the expected
window. Each size negotiated as configured and returned all replies
without reported allocation failures, skipped positions, ESP-NETIF
drops or station TX queue drops. The image sizes include test code,
DFS and the optional SoftAP relay.

| RX slots | App bytes | DRAM BSS bytes | IRAM text bytes | Awake | Maximum sleep |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | 629888 | 65168 | 73507 | 240/240 | 240/240 |
| 16 | 629904 | 65680 | 73519 | 240/240 | 240/240 |
| 32 | 629936 | 66704 | 73563 | 240/240 | 240/240 |

These runs verify negotiation and traffic. The AP can send shorter
aggregates, and the counters do not measure a throughput gain.

## Transmit path

### Transmit A-MSDUs

Set `CONFIG_CEDARMAC_TX_AMSDU=y` with [station priorities](#station-priorities)
enabled. This opt-in mode pairs two queued Ethernet packets in a single
QoS MPDU on an open or CCMP-protected HT link. Both must be unicast
from the station, with the same destination and TID. The combined
body, including both subframe headers, LLC/SNAP and inter-frame
padding, must fit in 1,508 bytes. This reuses the ordinary transmit
buffer. Only the first subframe has padding, if needed.

Both packets share one sequence number, one packet number on a
protected link and one acknowledgement. A failed transmission can
therefore lose both packets. There is no wait for a second packet.
The station sends frames individually when pairing is unavailable.
Four-address traffic and EAPOL are excluded. A-MPDU takes precedence
on a TID with an active TX agreement. The station never places an
A-MSDU inside an A-MPDU. The `tx_amsdu` statistic counts original
submissions, excluding retries.

Run the [paired test](api.md#two-board-wi-fi-test) with
`python tests/wifi_pair.py --case amsdu`. It sends four bursts of eight
numbered UDP packets on TID 5. The ESP-IDF AP checks the payload IDs
in each burst. The host also requires a positive change in
`tx_amsdu`, HT acknowledgements and no handoff drops.

To test the CedarMAC receiver, flash the same paired CedarMAC build on
both boards and run `python tests/wifi_pair.py --case amsdu-cedar`.
The CedarMAC SoftAP checks the same 32 datagrams. Swap `--cedar` and
`--reference` to reverse the station and AP roles.

With the driver in `ad84c9d`, two M5StickC Plus2 boards, ESP-IDF
v6.1.1, DFS on the station and burst defaults on the reference AP,
two runs with TX A-MPDU disabled returned 64/64 datagrams. The station
submitted 11 and 12 pairs. Two runs with both transmit modes enabled
returned 64/64 with 12 and 11 pairs. The same build also passed the
[480-request sleep test](sleep.md#paired-ht20-burst-test).

### Transmit A-MPDUs

By default the station requests immediate Block ACKs for TID 0 when
TX aggregation is enabled. An explicit refusal keeps individual transmissions. An unanswered
request can be retried twice, with a fresh dialog token and current
starting sequence.

The [radio task](../components/cedarmac/cedarmac.c) sends the first frame
immediately if nothing else is queued. It can pack up to eight queued
frames into an A-MPDU on one TID, bounded by its negotiated window. Two
full-size frames fit in the same space as a longer burst of short TCP
acknowledgments. Before taking another packet, the driver reserves room
for a maximum-size frame and checks both the DMA buffer and the ESP32's
12-bit aggregate length. The latter includes delimiters and any spacing
the peer requests.

If no member is acknowledged, the station can retry the entire burst
once at an HT fallback rate with a long guard interval. This consumes
one retry per member. A partial Block ACK skips that step. The station
then retries only the missing members, in sequence order, before
admitting new data. Each retry retains the original sequence and CCMP
packet number. A key change cancels pending retries.

Three consecutive bursts on a TID with no confirmed members reduce the rate.
Eight close that agreement. The burst and member counters include
repeated aggregates.

### Multiple transmit agreements

With station WMM and TX A-MPDU enabled, set
`CONFIG_CEDARMAC_TX_BA_MULTI=y` to allow a separate agreement for
each TID from 0 through 7. All use the same DMA buffers. The first
successful HT frame on a TID makes it eligible for negotiation. The
station submits one request at a time during idle gaps. New arrivals
can wait up to 200 ms for a response. The peer can decline individual
priorities or limit the number of simultaneous agreements. Each
accepted TID has its own sequence space, window, timeout and missed
Block ACK count. Enabling all eight adds 224 bytes of static RAM in
the ESP32 paired firmware across the station and the scan receiver.

Use the [paired test](api.md#two-board-wi-fi-test) with the option on
the station. Run `python tests/wifi_pair.py --case multi-ba`. The
station sends four rounds of eight UDP datagrams each on TIDs 0, 5,
6 and 1 in that order. The AP checks every payload ID. The runner
also requires active agreements **and** confirmed aggregate members
on TIDs 0, 5 and 6 during the same association.

Two M5StickC Plus2 boards with ESP-IDF v6.1.1, the station in
`5f64bc5` with DFS and AP relay compiled in, and the stock AP with
[burst defaults](../tests/espnow_peer/sdkconfig.burst.defaults) passed
three runs, 384 of 384 UDP datagrams. The AP accepted six-frame
windows on TIDs 0, 5 and 6. TID 1 continued with individual frames.
The same build returned all 480 [HT20 echoes](sleep.md#paired-ht20-burst-test).
The [host tests](../tests/aggregation_test.c) exercise all eight
agreements with separate expiry and teardown.

### Transmit registers

The following hardware details were checked against ESP-IDF v6.1.1
(`051e4c4eb20`) on an ESP32-PICO-D4, using a separate reference build.
CedarMAC programs the [transmit descriptors and PHY fields](../components/cedarmac/tx_dma.c)
directly. The [link check](../cmake/verify_wifi.cmake) verifies the station
functions and excludes the reference Wi-Fi MAC libraries. Both builds use
Espressif's PHY and RTC libraries.

| ESP32 observation | How the station uses it |
| --- | --- |
| A four-byte prefix precedes each TX member in DMA. | Encode the MPDU length including FCS, any extra delimiter count and the low sequence byte. Bit 29 marks each member's first descriptor. Bit 30 ends the entire chain. |
| PLCP0 requests a Block ACK with bit 25. HT-SIG bit 27 marks an aggregate. | Count delimiters, required spacing and alignment padding between MPDUs. The final MPDU has no trailing padding. |
| The block acknowledgement contains a TID, a 12-bit starting sequence and two bitmap words. | Read all three registers before clearing TX completion. Accept bitmap bits only for a successful exchange and the matching TID and sequence. |

Further reading includes [Espressif's MAC protocol guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-guides/wifi-driver/wifi-mac-protocols.html)
and the [mac80211 aggregation interface](https://docs.kernel.org/driver-api/80211/mac80211-advanced.html).

## Fragmentation and reassembly

The station and SoftAP can exchange fragmented legacy and QoS unicast
data on open and CCMP infrastructure links. Both options default to off.
Enable reassembly alone to receive fragments while retaining transmit
aggregation. Enable all three settings below to split outgoing packets
at 512 bytes, including the MAC header, optional CCMP overhead and FCS.

```
CONFIG_CEDARMAC_FRAGMENT=y
CONFIG_CEDARMAC_FRAGMENT_TX=y
CONFIG_CEDARMAC_FRAGMENT_THRESHOLD=512
```

The threshold ranges from 256 to 2346 bytes. A 1500-byte IPv4 packet
with LLC/SNAP on a QoS CCMP link carries 1508 bytes of data. At 512
bytes, the first three MPDUs each carry 466 bytes, and the last one
carries 110. Each gets its own CCMP packet number and ACK. Retries use
the original encrypted MPDU. The next piece uses the same sequence
number and increments the fragment number. A failed piece ends the
packet. The transmitter allocates only the unsent payload and a small
descriptor while the chain is active.

Each peer can have one incomplete packet. Reassembly allocates about
1.6 KiB on the first fragment and releases it on completion, link
teardown or expiry after 512 ms. The receiver requires ordered fragments
with matching addresses, priority, sequence and protection. On CCMP
links it also checks each piece and requires consecutive packet numbers.
Only the complete packet goes to Ethernet.

Transmit fragmentation disables transmit A-MSDU and A-MPDU on this build.
Receive aggregation remains available. The receiver skips fragments on
TIDs with a receive Block ACK agreement. Group frames, WDS, TKIP, key
exchanges and management frames stay outside this path. SoftAP keeps
power-save releases to a sleeping client in one MPDU.

For the paired test add the settings above to both
[Wi-Fi test builds](api.md#testing-an-accepted-transition-with-two-boards)
using the API and pair defaults. Run `python tests/wifi_pair.py --case fragments`
with the station on `--cedar` and the AP on `--reference`. The test checks the
contents of each 1472-byte UDP payload and the change in both receive
counters. Short control packets must leave both counters unchanged.

On two M5StickC Plus2 boards with ESP-IDF 6.1.1, three fresh WPA2-CCMP
associations at 512 bytes passed 144 of 144 full-size packets. The same
boards exchanged another 96 of 96 packets at thresholds of 256 and 1553
bytes, swapping roles halfway through. The latter threshold leaves a
one-byte tail.

Run `--case fragments-idf` with the stock ESP-IDF peer on `--reference`
to check the two transmitters independently. With the threshold at 512
bytes, both the stock station and stock SoftAP received all 24 full-size
packets sent to each. Host tests also cover open links, retries,
cancellation and expiration.

## Earlier laptop-to-station measurements

The laptop and the ESP32-PICO-D4 both used Wi-Fi on the same WPA2-CCMP
test AP. The ESP32 ran at 160 MHz and stayed awake. The comparison used
the iPerf 2 receiver from `90be7c6`, a 23,040-byte TCP window and 1,200-byte
UDP payloads. The TCP/IP input queue held 64 packets, the UDP socket 32
and the TCP socket 18. Each row used three trials per stream at five seconds
each. The stock reference used HT40, the same socket receiver and a small
instrumentation hook to read TX configuration. Its firmware is separate
from this project.

TCP entries give median received Mbps and the range. UDP entries give
median received Mbps and pooled packet loss at the indicated offered
rate. RX and TX refer to aggregation at the ESP32.

| Configuration | TCP | UDP 8 Mbps | UDP 12 Mbps | UDP 16 Mbps |
| --- | ---: | ---: | ---: | ---: |
| Earlier station, b/g | 6.50 (6.32–7.31) | 7.97 / 0.00% | 9.53 / 10.95% | 10.80 / 30.97% |
| HT20, RX | 6.82 (6.65–8.54) | 7.96 / 0.02% | 11.93 / 0.63% | 15.52 / 2.23% |
| HT20, RX and TX | 8.32 (4.47–8.52) | 7.85 / 1.34% | 11.29 / 4.93% | 15.00 / 3.76% |
| HT40, RX | 6.93 (6.89–8.15) | 7.90 / 0.61% | 11.56 / 4.00% | 15.39 / 3.79% |
| HT40, RX and TX | 8.24 (7.88–8.50) | 7.84 / 3.40% | 11.00 / 10.47% | 12.16 / 23.14% |
| ESP-IDF reference | 6.79 (6.68–7.85) | 7.80 / 2.85% | 11.15 / 6.64% | 14.37 / 8.03% |

The builds ran sequentially in a shared channel. Rates varied considerably
even within a row. The RX-only rows predate the change to reserve HT ACK
airtime. A separate three-trial HT20 TCP test with TX aggregation and
ten-second streams measured 7.10–7.67 Mbps, median 7.63. These runs
demonstrate interoperability on this AP. They cannot establish a general
throughput ranking or isolate the effect of each radio setting.

The receiver itself mattered. Before the lwIP and UDP read changes,
the previous b/g firmware at `9a3ef17` measured 4.47 Mbps TCP and lost
27.64% at 8 Mbps UDP. The first HT20 build reached 4.27 Mbps TCP and lost
27.46% at that same UDP target. Changing the receive queues and draining
multiple datagrams per wakeup improved both modes.

To repeat a station test, select the width and aggregation options and
enable the benchmark receiver. Rebuild, flash and close the serial monitor.

```sh
python tools/benchmark.py --seconds 5 --repeat 3 --udp-size 1200 --udp-mbps 8 12 16 --require both-ampdu
```

Use `--require ampdu` for RX-only runs and omit `--require` for b/g.
Add `--require-width 40` for a wide-channel comparison. The summary and
JSON show the width and guard interval of the first acknowledged HT
transmission and first delivered HT frame. The radio counters are periodic
snapshots. Socket byte counts and UDP loss are measured for each stream.

## Where UDP packets went

The HT20 tests with bidirectional aggregation sometimes showed almost
every packet reaching the network interface while iPerf reported loss.
A separate diagnostic image counted failed lwIP mailbox posts and buffer
allocations. In an 18-second run at 16 Mbps, iPerf received 24,950 of
30,002 packets. All 5,052 missing packets matched failed posts to the
32-entry UDP receive queue. The TCP/IP input queue and allocation counters
showed zero failures. The normal firmware has no lwIP instrumentation.

The next runs alternated receiver priorities in the same boot. With the
original nonblocking reads, putting the receiver above lwIP filled the
TCP/IP input queue and dropped throughput to a median 6.76 Mbps. With
the usual priority, four eight-second streams at 16 Mbps gave a median
14.39 Mbps with 9.71% pooled loss. The corresponding timed-read trials
gave 15.53 Mbps with 2.56% loss. The [receiver](../main/benchmark.c) now
waits up to 20 ms for another datagram between reads. It checks the TCP
listener after a final datagram, a timeout or 32 reads.

The next HT20 tests varied the ESP-IDF settings with timed reads enabled.
Each row covers four eight-second streams of 1,200-byte datagrams at
16 Mbps on a 160 MHz CPU. The test firmware alternated priorities within
each boot. Only the runs at the original receiver task priority are
included here.

| Build and scheduling | UDP queue | Median RX Mbps | Lost / sent | Loss |
| --- | ---: | ---: | ---: | ---: |
| `-Og`, no CPU affinity | 32 | 15.53 | 1,364 / 53,341 | 2.56% |
| `-Og`, no CPU affinity | 64 | 15.94 | 198 / 53,343 | 0.37% |
| `-Og`, lwIP pinned to core 0 | 32 | 15.84 | 80 / 53,341 | 0.15% |
| `-O2`, no CPU affinity | 32 | 15.92 | 24 / 53,342 | 0.045% |

The larger queue left as little as 34,324 bytes of free heap in that
boot. Pinning lwIP to the radio core shifted drops to the TCP/IP input
queue. The [project defaults](../sdkconfig.defaults) use `-O2` with
the original task scheduling and 32-entry UDP queue. The optimized
diagnostic build kept at least 115,032 bytes of free heap through all
trials, including the higher load at 24 Mbps.

These are separate runs on a shared channel. The 24 Mbps tests were
less reliable. In one optimized run at the original priority, the socket
missed 6,898 of 20,002 packets and only 405 of those matched failed
UDP queue posts. Socket loss alone cannot identify a radio problem.

## Checking bursts in both directions

The iPerf listener receives data. During TCP it also transmits small TCP
acknowledgements. To check larger outbound frames, the Linux
[echo test](../tests/ht_echo.py) sends random payloads of eight sizes up
to 1,472 bytes. A correct ICMP reply brings the same bytes back through
the AP. The test requires received A-MPDU traffic and additional outgoing
members confirmed by a Block ACK.

```sh
python tests/ht_echo.py
python tests/ht_echo.py --burst 12
python tests/ht_echo.py --burst 24
python tests/ht_echo.py --burst 24 --count 7200 --require-width 20
```

Each invocation resets the board. The default is 360 requests at an
average of 60 per second. The final example sends 7,200 requests over
two minutes and requires HT20. The test reads serial status between
bursts and waits for a final counter report. Loss, duplicates and altered
payloads are reported separately. The default loss allowance is zero.

With maximum modem sleep the last burst can still be buffered at the AP
when the 800 ms final wait expires. The test keeps listening for one
additional scheduled interval if replies are outstanding, capped at five
seconds. It reports late replies and checks their bytes and sequence
numbers in the same way. It sends each request once. On an M5StickC
with a 100 TU beacon interval and a listen interval of ten, ten of 288
replies across 24 short runs arrived after the original deadline.
All ten arrived intact, with the latest about 1.21 s after the last send.

These tests exposed a queue limit. With an immediate return on a full
eight-entry queue, three runs lost 15, 33 and 21 replies respectively.
The lwIP handoff drop counter matched each loss count. A 20 ms wait
helped, but one measured radio completion took 20.6 ms. A subsequent
50 ms budget also expired while draining requests buffered during sleep.
Both station builds now wait up to 150 ms (in scheduler ticks) only on
a full queue. The radio task and AP submissions never wait for a slot.
This bounds the extra latency at the cost of occasionally pausing the
lwIP sender. See the [Linux AP comparison](sleep.md#linux-ap-burst-test).

The serial `handoff drops` value includes allocation and enqueue failures.
`waits` counts cases where an immediate enqueue failed. `unconfirmed`
includes transmissions for which the station received no confirmation,
even if the peer received the data. These counters accumulate over a
boot. HT and aggregate frame counters reset at association. The reorder
window's delayed, duplicate, skipped and allocation failure counts apply
to its current Block ACK agreement.

After the queue change in `52de402`, the same board and AP gave these
results with receive and transmit aggregation enabled. The receive
counts cover three independent boots per configuration. Every received
reply matched its entire random payload, with no duplicates.

| Width | Burst of 6 | Burst of 12 | Burst of 24 | Queue waits | Queue drops |
| --- | ---: | ---: | ---: | ---: | ---: |
| HT20 | 360 / 360 | 360 / 360 | 360 / 360 | 121 | 0 |
| HT40 | 359 / 360 | 360 / 360 | 360 / 360 | 107 | 0 |

The first HT40 run failed the strict zero-loss test. The counters did
not establish where the single missing packet was lost. With the bounded
wait, three eight-second TCP streams gave medians of 8.21 Mbps on HT20
and 6.35 Mbps on HT40. In the HT20 test, pooled UDP loss varied from
5.10% at 8 Mbps to 16.52% at 16 Mbps. Use the numbers for this test setup
only. Even the same AP and board showed substantial variation over time.

Five more HT20 boots with the EAPOL retry change in `d42f8be` each
installed WPA2 keys, sent and received HT frames, acquired a DHCP lease,
and obtained three gateway ping replies. Four of the five needed a
second authentication round after a quick reset. One boot used a key
retry. All five completed without a handshake timeout.

### Timing the transmit queue

On a loaded link the driver could spend much of the former 50 ms wait
on an earlier frame. At 115200 baud, printing one periodic report
occupied the radio task for 33–37 ms. One queue timeout coincided with
printing and another happened between reports. Since `208fc52` the
radio task hands a copy of its counters to the ESP-IDF event loop without
waiting. This took 40–209 microseconds over 13 measured reports. The
driver skips a report if the event queue is full.

The AP changed primary channels during the first retry experiment. The
station lost its link at 84 seconds on the old channel. That run is
excluded. In three subsequent boots with channel fallback enabled, the
station started on the configured channel, found the AP on its new
channel, completed WPA2 and DHCP, and obtained nine of nine gateway
ping replies.

A separate HT40 test image alternated the third retry of large data
frames between 1 and 6 Mbps when both were in the AP's rate set. The
laptop sent 7,200 mixed-size requests in bursts of 24 and received
7,173 replies. Time below includes contention, transmission and waiting
for completion. The third retry was the last in that build.

| Third retry | Attempts | No confirmation | Mean time | Maximum |
| --- | ---: | ---: | ---: | ---: |
| 1 Mbps | 42 | 7 | 15.49 ms | 25.86 ms |
| 6 Mbps | 42 | 5 | 4.60 ms | 12.31 ms |

The shorter wait motivated the change for large frames. These samples
are too small to establish a reliable difference in delivery probability.

The transmit queue now holds 16 frames, enough for two default receive windows.
The extra eight slots cost 64 bytes on the ESP32 for pointers and lengths.
Each queued Ethernet frame also occupies heap until the radio takes it.
In consecutive 7,200-request HT40 tests, increasing the queue from eight
to 16 entries reduced waits from 1,768 to 713. Handoff drops went from
four to three and missing replies rose from 32 to 40. These trials show
fewer waits, with no clear improvement in delivery.

A diagnostic build then tried a fourth retry at the basic rate. The AP
confirmed 22 of 28 such attempts, including 12 of 16 large frames. Four
out of 7,200 echo replies were missing. The driver added that retry
for HT data, increasing the contention window up to the AP's WMM limit.

The [Linux AP burst test](sleep.md#linux-ap-burst-test) later recorded
replies that exhausted all four retries with sleep both on and off.
The station now inserts two extra attempts at the legacy fallback
before the last two tries. Each reuses the original MPDU. This trades
some latency and airtime on congested links for additional chances
of delivery. Control frames, SoftAP transmissions and the limit on
repeating a whole A-MPDU are unchanged.

## Scope

The station aggregation tests used WPA2-Personal with CCMP. The
open-network and A-MSDU receive paths have host coverage. The AP
sent A-MPDUs in the tests. The station supports up to two RX
agreements and eight TX agreements, one spatial stream and no background
20/40 MHz coexistence scans. Use HT20 unless testing a known channel pair.
