# ESP-IDF behavior on the original ESP32

The [same application](../tests/idf_behavior/main/app.c) ran against ESP-IDF
v6.1.1 and CedarMAC in [ESP Emulator 1.6.0](https://github.com/espressif/esp-emulator/releases/tag/v1.6.0).
Each driver reproduced its results across five fresh boots. These counts
describe the emulator. The [live mode test](api.md#changing-roles-while-running)
also checks event order and traffic on hardware.

**For portable applications**, select the mode explicitly before start,
keep a single owner for scan results and disconnect before changing
the station role. Wait for both APSTA stop events before freeing shared
resources. Use the station IP event to begin IPv4 traffic.

## Results

The [complete comparison](../tests/idf_behavior/esp32.txt) records the
stock result first. A second result after `|` shows a difference.

| Observation | Count |
| --- | ---: |
| Calls made on both drivers | 319 |
| Same return and selected outputs | 306 |
| Different return codes | 1 |
| Same return code, different outputs | 12 |
| Stages with events on either driver | 22 |
| Same event sequence and selected fields | 17 |
| Same event order, different fields | 5 |
| Different events or counts | 0 |

The application exercised 89 Wi-Fi functions on CedarMAC and 88 on stock.
Of the 88 shared functions, 4 differed in at least one case. Several
calls exercise the same function in different states. Matching an error
code alone says little about a feature's working behavior.

The ESP32 reference libraries lack a definition for `esp_wifi_get_csi_config()`
despite its declaration. Two calls to this getter, stopped and started,
are marked `SKIP` on stock and excluded from the 319 paired calls.
The [API inventory](api.md#api-inventory) checks linked names separately.

## Events an application can observe

The event names below omit the Wi-Fi and IP prefixes. The test compares
callback order within each stage. It ignores timestamps and whether a
callback ran before the initiating call returned.

In the saved trace, `HOME` lists the old and new primary/secondary
channel pairs. `SCAN_DONE` gives status and result count. `STA_CONNECTED`
gives channel, authentication mode, association ID and SSID length.
`STA_DISCONNECTED` gives the reason code.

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
| Start SoftAP on channel 6 | HOME_CHANNEL_CHANGE → AP_START → NETIF_UP | Same order, different secondary channel |
| Start APSTA on channel 6 after stopping the AP | HOME_CHANNEL_CHANGE → STA_START → HOME_CHANNEL_CHANGE → AP_START | Same order, different secondary channels |
| Stop APSTA | STA_STOP → AP_STOP | Same |
| Add an AP to the idle station | HOME_CHANNEL_CHANGE → AP_START | Same order, different secondary channel |
| Remove the station from APSTA | STA_STOP | Same |
| Replace the AP with a station | AP_STOP → STA_START | Same |

Both drivers reported reason 8 on local disconnect. Both started the
station before the AP in APSTA. Both tuned the initial station
channel and then the AP channel. CedarMAC waits for both tunes and AP
startup to succeed before announcing the sequence. There is no duplicate
home event when the channels are equal. All 22 stages now match in
event count and order. The five field differences reflect the AP's
secondary channel, including when a subsequent station or null-mode
start reports the old channel.

## Return codes and settings

| Call or state | ESP-IDF v6.1.1 | CedarMAC |
| --- | --- | --- |
| Initialize a second time | ESP_ERR_INVALID_STATE | Same |
| Set mode to WIFI_MODE_MAX | ESP_ERR_INVALID_ARG | Same |
| Running STA → APSTA → AP | Both changes succeed | Same on an idle station with an AP profile |
| Read band, band mode or channel before start | ESP_OK | Same |
| Read the inactive interface's protocol, bandwidth or profile | ESP_OK | Same, different default bandwidth |
| Set valid scan defaults before start | ESP_ERR_WIFI_NOT_STARTED | Same |
| Start a second scan while scanning | ESP_OK, replaces the scan | Same |
| Stop an idle scan on a running STA | ESP_OK | Same |
| Disconnect an idle, running STA | ESP_OK | Same |
| Read association ID on an idle, running STA | ESP_OK, output unchanged | Same |
| Deinitialize while running | ESP_ERR_WIFI_NOT_STOPPED | Same |
| Select retry count, security sorting or nondefault AP beacon, DTIM or rekey interval | ESP_OK | Same |
| Configure the stopped STA's explicit 1 Mbps transmit rate with `esp_wifi_config_80211_tx` | ESP_FAIL | ESP_OK |

The default bandwidth setting was 40 MHz on stock and 20 MHz on
CedarMAC. The test did not measure the negotiated link width. The
station PMF capability and the event mask after reinitialization agree.

## Where the stock driver differs from the guide

- The [mode reference](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html#_CPPv417esp_wifi_set_mode11wifi_mode_t)
  specifies STA by default. With SoftAP enabled and blank storage, stock
  reported AP and CedarMAC reported STA.
- The [scan event guide](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html#wifi-event-scan-done)
  excludes blocking scans. Both drivers reported successful blocking
  completion here. Both also replaced an active scan.
- The [association ID reference](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1646-L1655)
  specifies zero when disconnected. Both drivers wrote zero while stopped and
  left the test value 65535 untouched on a running, idle station.

## Reproduce without boards

Activate an unmodified ESP-IDF v6.1.1 checkout with its Wi-Fi libraries
present. Put `esp-emu` on PATH or pass `--emu /path/to/esp-emu`.
From the CedarMAC root, run

```sh
python tests/idf_behavior/run.py --repeat 5
```

The runner checks the linker maps, boots a fresh flash image for every
run and compares both traces with the saved results. A changed or
incomplete trace fails the check. Add `--strict` to fail on known differences
too. Use `--report /tmp/observed.txt` to save a new comparison for review.
The default build directory is `build-idf-behavior/`.

The probe uses disposable NVS, synthetic names, an open [virtual AP](https://github.com/espressif/esp-emulator/blob/v1.6.0/docs/guides/NETWORKING.md)
and DHCP. It never reads the project's Wi-Fi profile. **Use the probe
only in the emulator.** It resets Wi-Fi storage and starts a test AP.
Each boot runs the cases in sequence. Later calls can reflect earlier
settings, including across a driver restart.

For station reception, ESP Emulator 1.6.0 supplies four trailing zero
bytes where CedarMAC expects a word-aligned DMA length after FCS removal.
Without an adjustment the station found no AP. A [test-only adapter](../tests/idf_behavior/main/esp_emu_rx.c)
corrects the length for this open, nonaggregated input and passes the
original bytes to the driver. The adapter supplies no API returns, events
or network responses. It is inactive during the AP and APSTA tests and
absent from production builds.

The test covers selected fields and inputs. It does not establish RF
performance, encrypted link behavior, recovery under packet loss or
compatibility with every parameter combination.
