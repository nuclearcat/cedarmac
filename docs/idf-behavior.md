# ESP-IDF behavior on ESP32

**On ESP32 boards**, we compared [SoftAP startup events](#board-check)
on two M5StickCs and checked [transmit rates](#transmit-rate-on-hardware)
at the receiving radio. Two M5StickC Plus2 boards also exchanged traffic
through [live mode changes](api.md#smartconfig-and-live-role-changes).

**In software**, a separate [417-call comparison](#results) checks return
values, output fields and event order against ESP-IDF v6.1.1. See the
[hardware test index](../TESTING.md) for over-the-air coverage.

**For portable applications**, select the mode explicitly before start,
keep a single owner for scan results and disconnect before changing
the station role. Wait for both APSTA stop events before freeing shared
resources. Use the station IP event to begin IPv4 traffic.

## Priorities

For applications moving between drivers, address the differences in
[roadmap item 4](../TODO.md#progress-checklist) in this order.

1. Use `WIFI_EVENT_AP_START` for readiness. Enable the [optional channel
   notifications](#softap-startup-notifications) if the application counts them.
2. Use `esp_wifi_config_80211_tx_rate()` for live [rate changes](#transmit-rate-on-hardware).
   The full setter can return success on stock while the old rate stays in use.
3. Set the mode and bandwidth explicitly if the application relies on their defaults.

**Configurable differences.** CedarMAC defaults to STA and 20 MHz.
Applications that rely on stock defaults can select the
[initial AP mode](#initial-mode) and [40 MHz preference](#bandwidth-preference)
independently. APSTA stays at 20 MHz.

**Fixed and tested** — both bandwidth setters now return `ESP_ERR_INVALID_ARG`
for an inactive interface. Home-channel events retain the last reported
channel across Wi-Fi deinit and restore within one boot. By default, a
same-channel restart emits no redundant change. The optional SoftAP startup
events [matched ESP-IDF on two M5StickCs](#board-check).

## Results

The numbers in this table come from [ESP Emulator 1.6.0](https://github.com/espressif/esp-emulator/releases/tag/v1.6.0).
The [same application](../tests/idf_behavior/main/app.c) ran with each
driver and a virtual AP. Each driver reproduced its results across five
fresh boots. The [board checks](#board-check) are reported separately.

The [default comparison](../tests/idf_behavior/esp32.txt) records the stock
result first. A second result after `|` shows a difference. The same probe
also ran with [AP compatibility](../tests/idf_behavior/ap-compat.defaults)
and the [40 MHz preference](../tests/idf_behavior/ht40.defaults).

| Observation | Default | AP options | Prefer HT40 | Both |
| --- | ---: | ---: | ---: | ---: |
| Calls made on both drivers | 417 | 417 | 417 | 417 |
| Same return and selected outputs | 400 | 403 | 410 | 413 |
| Different return codes | 4 | 4 | 4 | 4 |
| Same return code, different outputs | 13 | 10 | 3 | 0 |
| Stages with events on either driver | 32 | 32 | 32 | 32 |
| Same event sequence and selected fields | 25 | 27 | 26 | 28 |
| Same event order, different fields | 5 | 5 | 4 | 4 |
| Different event counts or order | 2 | 0 | 2 | 0 |

The probe retains the original 319 paired calls and 22 event stages.
Seven more calls and one event stage check [SoftAP client addresses](idf-compatibility.md#softap-client-addresses).
From `save20` through `restored_sta`, 45 calls and nine event stages check
saved settings, restarts and rate setters. Both event-count differences
occur in this group. Another 46 calls check [interface drivers and IPv6
neighbors](idf-compatibility.md#interface-and-supplicant-helpers). Six run
before, during and after SoftAP operation. The remaining 40 run after
`restored_sta`.

With both sets of options, all 32 event sequences matched. The four
field differences concern the secondary channel in or after APSTA.
All four return-code differences came from `esp_wifi_config_80211_tx()`.

The recorded calls cover 96 Wi-Fi functions on CedarMAC and 95 on stock.
They include the AP address helper and six functions in `esp_wifi_netif.h`.
The test also destroys each driver during cleanup. Of the 95 shared
functions with recorded results, 4 differed in the default build. Several
calls exercise the same function in different states. Matching an error
code alone says little about a feature's working behavior.

The ESP32 reference libraries lack a definition for `esp_wifi_get_csi_config()`
despite its declaration. Two calls to this getter, stopped and started,
are marked `SKIP` on stock and excluded from the 417 paired calls.
The [API inventory](api.md#api-inventory) checks definitions separately.
The default comparison enables [CedarMAC NVS and CSI](../tests/idf_behavior/cedar.defaults).
For applications using their own defaults, see the [SDK example builds](idf-compatibility.md#sdk-examples)
and [configuration checks](idf-compatibility.md#configuration-checks).

## Events an application can observe

The table summarizes the [software comparison](#results). Event names
omit the Wi-Fi and IP prefixes. The test compares
callback order within each stage. It ignores timestamps and whether a
callback ran before the initiating call returned.

In the saved trace, `HOME` lists the old and new primary/secondary
channel pairs. `SCAN_DONE` gives status and result count. `STA_CONNECTED`
gives channel, authentication mode, association ID and SSID length.
`STA_DISCONNECTED` gives the reason code. `AP_LEASE 1` means that the
DHCP server assigned the expected address to the synthetic client.

| Action | ESP-IDF v6.1.1 | CedarMAC |
| --- | --- | --- |
| Join or rejoin the virtual AP | STA_CONNECTED → NETIF_UP → GOT_IP | Same |
| Join a missing network | STA_DISCONNECTED, reason 201 | Same |
| Finish an asynchronous scan | SCAN_DONE, status 0, one result | Same |
| Cancel an asynchronous scan | SCAN_DONE, status 1, zero results | Same |
| Finish a blocking passive scan | SCAN_DONE | Same |
| Start another scan, then cancel | Two canceled completions | Same |
| Disconnect explicitly | STA_DISCONNECTED → NETIF_DOWN | Same |
| Stop while connected | STA_DISCONNECTED → STA_STOP → NETIF_DOWN | Same |
| Start SoftAP on channel 6 with default width | HOME_CHANNEL_CHANGE → AP_START → NETIF_UP | Same order, different secondary channel |
| Request a lease on the local SoftAP interface | ASSIGNED_IP_TO_CLIENT | Same address |
| Start a 20 MHz SoftAP on channel 6 after STA | HOME_CHANNEL_CHANGE twice → AP_START → NETIF_UP | HOME_CHANNEL_CHANGE once → AP_START → NETIF_UP |
| Restart that SoftAP on the same channel | HOME_CHANNEL_CHANGE twice → AP_START | AP_START |
| Start APSTA with both interfaces set to 20 MHz | HOME_CHANNEL_CHANGE → STA_START → HOME_CHANNEL_CHANGE → AP_START | Same order and fields |
| Start APSTA on channel 6 after stopping the AP | HOME_CHANNEL_CHANGE → STA_START → HOME_CHANNEL_CHANGE → AP_START | Same order, different secondary channels |
| Stop APSTA | STA_STOP → AP_STOP | Same |
| Add an AP to the idle station | HOME_CHANNEL_CHANGE → AP_START | Same order, different secondary channel |
| Remove the station from APSTA | STA_STOP | Same |
| Replace the AP with a station | AP_STOP → STA_START | Same |

Both drivers reported reason 8 on local disconnect. In APSTA both started
the station before the AP. CedarMAC waits for both channel changes and AP
startup to succeed before announcing the sequence.

With the **default width**, the AP's secondary channel differs in
`softap`, `dual`, `stop_scanning`, `add_ap` and `null_mode`. A later
event can carry this difference in its old channel.

### SoftAP startup notifications

With **20 MHz selected explicitly**, stock briefly reports a secondary
channel above channel 6, then clears it before `AP_START`. CedarMAC reports
the move directly to channel 6 with no secondary channel. On restart,
stock repeats the two changes while CedarMAC stays on channel 6. In
`ap20`, `ap20_restart` and `dual20`, both drivers return the same final
pair from `esp_wifi_get_home_channel()`.

Enable `CONFIG_CEDARMAC_IDF_AP_START_EVENTS=y` for applications that rely
on the extra callbacks. It defaults off. On an AP-only 802.11n start with
20 MHz explicitly selected, including a saved selection,
CedarMAC reports a candidate secondary channel, then clears it before
`WIFI_EVENT_AP_START`. It remembers the preferred direction across stops
and skips the candidate if the current channel plan permits no pair.
On channel 6 the sequence matched stock on both start and restart.
With a narrower channel plan the reported direction can differ. CedarMAC
also skips this intermediate event in b/g-only mode. APSTA and 40 MHz
startup keep their usual events.

This option changes event delivery only. In the software comparison,
both `esp_wifi_get_channel()` and `esp_wifi_get_home_channel()` already
returned the final 20 MHz channel inside the first stock callback. The
callbacks do not establish whether the radio briefly used 40 MHz.

#### Board check

Build both [Wi-Fi test images](api.md#two-board-wi-fi-test) with the
current defaults. The CedarMAC pair configuration enables
`CONFIG_CEDARMAC_IDF_AP_START_EVENTS`. If reusing an existing test
configuration, check that it is on. Run

```sh
python tests/wifi_pair.py --case ap-start-events
```

Each driver starts and stops an idle station on channel 1, then starts
a temporary WPA2 AP on channel 6 twice. The test checks both transitions
before each `AP_START`, including the previous channel, and reads the
final 20 MHz home channel. No client needs to join.

**Hardware result.** Both images passed on five fresh boots each with two
M5StickCs (ESP32-PICO-D4). On all ten starts per driver, the first change
reported channel 6 with a secondary above, the second cleared the secondary
and `AP_START` followed. The first event's old primary was 1 on the initial
start and 6 on restart. The final home channel was 6 with no secondary.

**Software comparison.** The separate [API test](#results) also passed
on five boots per driver. Disabling the option produced a single change
before the first start.

## Return codes and settings

These are [software test results](#results). For observed transmission
rates, see the [two-board measurements](#transmit-rate-on-hardware).

| Call or state | ESP-IDF v6.1.1 | CedarMAC |
| --- | --- | --- |
| Initialize a second time | ESP_ERR_INVALID_STATE | Same |
| Set mode to WIFI_MODE_MAX | ESP_ERR_INVALID_ARG | Same |
| Running STA → APSTA → AP | Both changes succeed | Same on an idle station with an AP profile |
| Read band, band mode or channel before start | ESP_OK | Same |
| Read the inactive interface's protocol, bandwidth or profile | ESP_OK | Same, different default bandwidth |
| Set bandwidth on an inactive interface, either setter | ESP_ERR_INVALID_ARG | Same |
| Set bandwidth on `WIFI_IF_MAX` | ESP_ERR_WIFI_IF | Same |
| Reinitialize with APSTA and both 20 MHz widths saved in NVS | APSTA, 20 MHz on both | Same |
| Set valid scan defaults before start | ESP_ERR_WIFI_NOT_STARTED | Same |
| Start a second scan while scanning | ESP_OK, replaces the scan | Same |
| Stop an idle scan on a running STA | ESP_OK | Same |
| Disconnect an idle, running STA | ESP_OK | Same |
| Read association ID on an idle, running STA | ESP_OK, output unchanged | Same |
| Deinitialize while running | ESP_ERR_WIFI_NOT_STOPPED | Same |
| Select retry count, security sorting or nondefault AP beacon, DTIM or rekey interval | ESP_OK | Same |
| Set 1 Mbps before start or after stop with `esp_wifi_config_80211_tx_rate` | ESP_OK | Same |
| Set 1 Mbps and 11b before start or after stop with `esp_wifi_config_80211_tx` | ESP_FAIL | ESP_OK |
| Set the rate on a running, idle station with `esp_wifi_config_80211_tx_rate` | ESP_OK | Same |
| Set mode and rate on a running, idle station with `esp_wifi_config_80211_tx` | ESP_OK | ESP_ERR_WIFI_NOT_STOPPED |

### Connection retries

The [ESP-IDF v6.1.1 header](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi_types_generic.h#L587-L588)
recommends `WIFI_ALL_CHANNEL_SCAN` for `failure_retry_cnt`. On ESP32 the
stock driver also honored the count with `WIFI_FAST_SCAN`. The main
comparison joins the open virtual AP, obtains a DHCP lease and reconnects
with fast scan and two retries configured.

A [separate probe](../tests/idf_behavior/main/retries.c) calls
`esp_wifi_connect()` once per fresh boot. The virtual WPA2 AP and the
station use different fixed test passphrases to cause a failed join.
The [runner](../tests/idf_behavior/retries.py) counts entries into
authentication and checks the final `WIFI_EVENT_STA_DISCONNECTED`.
Both scan modes produced the same results on each driver.

| `failure_retry_cnt` | Authentication starts on each driver | Stock reason | CedarMAC reason |
| ---: | ---: | --- | --- |
| 0 | 1 | 204 | 204 |
| 1 | 2 | 202 | 204 |
| 2 | 3 | 204 | 204 |

Stock immediately retried after the first handshake timeout (204).
On this virtual AP the next authentication failed (202). CedarMAC
waits five seconds after a handshake failure and requires a fresh offer
from the same BSSID. Each CedarMAC attempt reached the handshake timeout.
Applications should account for different failure times and disconnect reasons.

With two fast-scan retries configured, both drivers connected on the first
attempt when the passphrases matched. Both reported `WIFI_REASON_NO_AP_FOUND`
(201) without starting authentication when the SSID was absent.
The single-AP test does not establish how stock selects among multiple
APs. See [CedarMAC's selection rules](scan.md#candidate-retries).

The matching WPA2 control above stops at `WIFI_EVENT_STA_CONNECTED`.
The [two-board test](scan.md#fast-scan-retries-on-two-boards) also
requires DHCP and pings. In a separate emulator check of that test's
serial commands, CedarMAC installed the WPA2 keys but lost the link
before DHCP (reason 200) with both zero and two retries. The stock
station obtained a lease with two retries. These results apply to the
virtual AP.

### Transmit rate on hardware

The [SDK reference](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1600-L1628)
places both setters between initialization and start. The
[two-board test](api.md#two-board-radio-test) also measures live changes
on an idle station. The peer checks the rate independently of the sender's
return code and TX callback.

| Operation | Stock ESP32 | CedarMAC |
| --- | --- | --- |
| Full setter before start | `ESP_FAIL`, previous rate retained | `ESP_OK`, requested rate used |
| Full setter while running | `ESP_OK`, previous rate retained | `ESP_ERR_WIFI_NOT_STOPPED`, previous rate retained |
| Stop and restart without setting a rate | Previous rate retained | Same |
| Rate-only setter while running | Next frame uses the requested rate | Same |

Two M5StickCs exchanged 256-byte unicast data frames on channel 6 at
1 Mbps, 6 Mbps, HT20 MCS 2 long GI and HT20 MCS 3 short GI. Each round
used distinct rates for the initial setting, the full setter before
start and the live request. The test checked all four operations at
each preset in both directions, on five boots per pairing.

| Stock peer | CedarMAC SDK | Passed frame checks |
| --- | --- | ---: |
| [v6.1.1](https://github.com/espressif/esp-idf/releases/tag/v6.1.1) | v6.1.1 | 160/160 |
| [v6.2-beta1](https://github.com/espressif/esp-idf/releases/tag/v6.2-beta1) | v6.1.1 | 160/160 |

Only the stock peer used the preview SDK. The full API comparison above
remains specific to v6.1.1.

The [host test](../tests/idf_driver_test.c) changes the rate while a
submission is pending. Its completion retains the original rate and the
next frame uses the new one. The AP and station settings stay independent.

#### Short-frame confirmations

The [two-board radio test](api.md#two-board-radio-test) also checks
whether a unicast TX callback reports success when the peer received
the packet. Run `--case confirmations` separately from the rate checks.
Each direction uses four repetitions of action and data frames at
32, 60, 96, 128, 256 and 512 bytes at 6 Mbps, MCS 2 long GI and MCS 3
short GI.

Both M5StickCs used ESP-IDF v6.1.1. Each receiver verified all 144
frames in every round. We repeated channel 6 after testing 1 and 11.

| Channel | CedarMAC TX confirmed | Stock TX confirmed |
| ---: | ---: | ---: |
| 6 | 128/144 | 144/144 |
| 1 | 144/144 | 144/144 |
| 11 | 144/144 | 144/144 |
| 6 again | 120/144 | 144/144 |

**Clues from channel 6**

- The stock peer verified all 288 CedarMAC frames. CedarMAC reported
  failure for 40 of 192 frames up to 128 bytes (20.8%) and none of the
  96 larger frames. The 32-byte action in `--case raw` also failed
  intermittently.
- In a separate check the stock peer received four copies of each of
  eight unconfirmed frames. Applications that retry after a failed
  callback should account for possible duplicates.
- Stock confirmed all 288 transmissions in the reverse direction.
  After swapping firmware between boards, both senders confirmed
  all 144 frames in one more round.

**Repeated frames despite success.** In a later series, `--report`
counted copies at the stock receiver after each CedarMAC transmission.
Every original arrived. A repeated frame is one token seen at least
twice. Extra copies count every reception after the first. Callback time
includes queueing, channel access and retries.

| Channel | TX confirmed | Repeated frames | Extra copies | Median callback | Median peer RSSI |
| --- | ---: | ---: | ---: | ---: | ---: |
| 6 | 144/144 | 16 | 20 | 2,483 µs | −17 dBm |
| 6, both power limits requested at 2 dBm | 143/144 | 17 | 25 | 2,402 µs | −32 dBm |
| 1 | 144/144 | 0 | 0 | 589 µs | −17 dBm |
| 11 | 144/144 | 0 | 0 | 609 µs | −21 dBm |
| 6 again | 144/144 | 13 | 18 | 2,389 µs | −17 dBm |

The median reported noise floor was −96 dBm in all five runs. In the
reverse direction the stock sender confirmed all 720 frames and the
peer saw one extra copy. Widening the random backoff on CedarMAC
retries in a separate experiment still left two missing confirmations
and 56 extra copies in 432 channel 6 submissions. We kept the original
timing. The frequency of the problem varies between runs and boards.

**Same sender and receiver.** Two M5StickC Plus2 boards stayed in
place. The first ran CedarMAC at `5cb26cf`, stock ESP-IDF v6.1.1
twice and CedarMAC again. The second always ran stock. Each pass
covered channels 1, 6 and 11, reversing the order between passes.
Use [the radio test](api.md#two-board-radio-test) at `e979377` with
`--report` and the default power limits. Use `--case confirmations`
for the mixed pair and `--case confirmations-idf` for two stock images.

The table combines the two passes per driver on the first board.
The same stock receiver verified every original.

| Sender in report | Channel | TX confirmed | Repeated frames | Extra copies | Median callback |
| --- | ---: | ---: | ---: | ---: | ---: |
| cedar | 1 | 288/288 | 0 | 0 | 590.5 µs |
| cedar | 6 | 286/288 | 35 | 49 | 2,357.5 µs |
| cedar | 11 | 288/288 | 1 | 1 | 602.5 µs |
| idf-first | 1 | 288/288 | 0 | 0 | 1,311.5 µs |
| idf-first | 6 | 288/288 | 0 | 0 | 2,075 µs |
| idf-first | 11 | 288/288 | 1 | 1 | 1,316 µs |

On channel 6, 33 of CedarMAC's 35 repeated frames were at most
128 bytes. Both unconfirmed frames were 96 bytes. The second CedarMAC
pass confirmed all 144 and still produced 26 extra copies. Median peer
RSSI was −23 dBm and the noise floor was −96 dBm for both senders
on that channel. In the reverse direction the second board confirmed
all 1,728 submissions across the three channels. The receivers saw
two extra copies, both with stock on the first board.

**Possible causes.** The noise floor does not measure channel occupancy.
Congestion and local interference remain open questions. The test cannot
distinguish an ACK the peer never sent from one the sender missed. Given
the pattern by frame length and board, check how quickly the sender
returns to receive mode, how its automatic gain control settles and when
it expects the ACK.

### Bandwidth preference

Both bandwidth getters report a preference. Read `esp_wifi_get_home_channel()`
for the active channel pair. A station configured for 40 MHz can be idle
on a single channel or [negotiate a 20 MHz link](ht.md#association-and-fallback).

To prefer 40 MHz when the application leaves the width unset, enable
`CONFIG_CEDARMAC_IDF_PREFER_HT40=y` and the desired role's support,
`CONFIG_CEDARMAC_HT40=y` for STA or `CONFIG_CEDARMAC_AP_HT40=y` for AP.
All three options default off. APSTA and b/g-only operation stay at
20 MHz. A saved or explicit 20 MHz choice survives mode and protocol
changes. `esp_wifi_restore()` clears it.

In a separate four-boot software test, the AP reported channel 6 with
the secondary above. After stop, limiting the range to channel 6 alone
or channels 4–8 made CedarMAC start at 20 MHz. Restoring the wider range
allowed 40 MHz again. The checks also covered saving 20 MHz for both
roles and reloading it from NVS.

An [AP explicitly set to 40 MHz](softap.md#ht40) refuses to start without
a permitted pair. While wide, CedarMAC rejects a country change that
would exclude the secondary channel. Stock accepted that change in this
software test. These checks cover reported channels and return codes only.

### Channel readback on hardware

Initialize `wifi_second_chan_t` before calling `esp_wifi_get_channel()`.
On an original ESP32 running stock v6.1.1 on channel 1 at HT20, the
four-byte output changed from `0x12345602` to `0x12345600` on each of
four reads. The getter returned `ESP_OK` and wrote only the low byte.
Using an uninitialized enum caused a false secondary-channel mismatch
in the [burst control](sleep.md#existing-wpa2-ap-burst-test).

The test now starts the output at `WIFI_SECOND_CHAN_ABOVE`, so it requires
the getter to change the value to `WIFI_SECOND_CHAN_NONE`. CedarMAC
[assigns the full enum](../components/cedarmac/idf_driver.c).

### Initial mode

The [mode reference](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html#_CPPv417esp_wifi_set_mode11wifi_mode_t)
specifies STA by default. The [software test](#results) checked the initial mode.
With SoftAP support, stock reported AP on blank
flash, with NVS disabled and after `esp_wifi_restore()`. With stock
`CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n` and CedarMAC `CONFIG_CEDARMAC_STA_ONLY=y`,
both reported STA in all three cases across five boots.

Enable `CONFIG_CEDARMAC_IDF_DEFAULT_AP=y` for applications that configure
an AP without first calling `esp_wifi_set_mode()`. A saved mode takes
precedence. Restore returns to AP mode. CedarMAC still requires an AP
profile. In a separate software test without one, stock started an open
network and CedarMAC returned `ESP_ERR_WIFI_SSID`.

## Other differences from the guide

- The [scan event guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html#wifi-event-scan-done)
  excludes blocking scans. Both drivers reported successful blocking
  completion here. Both also replaced an active scan.
- The [association ID reference](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1646-L1655)
  specifies zero when disconnected. Both drivers wrote zero while stopped and
  left the test value 65535 untouched on a running, idle station.

## Reproduce without boards

The commands below reproduce the API comparison only. For radio tests,
use the [two-board Wi-Fi](api.md#two-board-wi-fi-test) or
[transmit-rate](api.md#two-board-radio-test) procedure.

Activate an unmodified ESP-IDF v6.1.1 checkout with its Wi-Fi libraries
present. Put `esp-emu` on PATH or pass `--emu /path/to/esp-emu`.
From the CedarMAC root, run

```sh
python tests/idf_behavior/run.py --repeat 5
python tests/idf_behavior/run.py --repeat 5 --ap-compat
python tests/idf_behavior/run.py --repeat 5 --prefer-ht40
python tests/idf_behavior/run.py --repeat 5 --ap-compat --prefer-ht40
```

The second command enables the [two optional AP settings](../tests/idf_behavior/ap-compat.defaults)
in a separate build. It requires the stock results for the three initial
mode reads and the two explicit 20 MHz AP starts. The third enables
[HT40 for both roles](../tests/idf_behavior/ht40.defaults). It checks the
ten default width reads, the AP channel pair and the transition from that
pair to 20 MHz APSTA. The fourth checks both sets of options together.

The runner checks the linker maps, boots a fresh flash image for every
run and compares both traces with the saved results. A changed or
incomplete trace fails the check. Add `--strict` to fail on known differences
too. Use `--report /tmp/observed.txt` to save a new comparison for review.
The default build directory is `build-idf-behavior/`.

The main probe uses disposable NVS, synthetic names, an open [virtual AP](https://github.com/espressif/esp-emulator/blob/v1.6.0/docs/guides/NETWORKING.md)
and DHCP. It never reads the project's Wi-Fi profile. **Run this probe
only on a disposable ESP Emulator image.** It resets Wi-Fi storage and
starts a test AP.
Each boot runs the cases in sequence. Later calls can reflect earlier
settings, including across a driver restart.

Run the [connection retry check](#connection-retries) separately with
`python tests/idf_behavior/retries.py --repeat 3`. Each repetition boots
each driver eight times for six failure cases, a missing AP and a
successful WPA2 connection.

For station reception, ESP Emulator 1.6.0 supplies four trailing zero
bytes where CedarMAC expects a word-aligned DMA length after FCS removal.
Without an adjustment the station found no AP. A [test-only adapter](../tests/idf_behavior/main/esp_emu_rx.c)
corrects the length for nonaggregated input in both probes and passes the
original bytes to the driver. The adapter supplies no API returns, events
or network responses. It is inactive during the AP and APSTA tests and
absent from production builds.

The test covers selected fields and inputs. It does not establish RF
performance, encrypted link behavior, recovery under packet loss or
compatibility with every parameter combination.
