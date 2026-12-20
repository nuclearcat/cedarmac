# ESP-IDF behavior on ESP32

The [same application](../tests/idf_behavior/main/app.c) ran against ESP-IDF
v6.1.1 and CedarMAC in [ESP Emulator 1.6.0](https://github.com/espressif/esp-emulator/releases/tag/v1.6.0).
Each driver reproduced its results across five fresh boots. These counts
describe the emulator. The [live mode test](api.md#changing-roles-while-running)
also checks event order and traffic on hardware.

**For portable applications**, select the mode explicitly before start,
keep a single owner for scan results and disconnect before changing
the station role. Wait for both APSTA stop events before freeing shared
resources. Use the station IP event to begin IPv4 traffic.

## Priorities

The remaining differences in [roadmap item 4](../TODO.md#progress-checklist)
are ranked by their impact on application code.

| Rank | Difference | Next step |
| ---: | --- | --- |
| 1 | **20 MHz SoftAP events.** The [optional notifications](#softap-startup-notifications) match stock on start and restart in the emulator. | Verify the event sequence on hardware. Use `WIFI_EVENT_AP_START` to detect startup. |
| 2 | **Full rate setter while running.** Stock returns success with no observable rate change. CedarMAC returns `ESP_ERR_WIFI_NOT_STOPPED`. | Compare the received rate on hardware. Use the rate-only setter for live changes. |
| 3 | **Initial mode.** With SoftAP support, stock reports AP and CedarMAC defaults to STA. Station-only builds agree. | Select the mode explicitly or enable the [optional AP default](#initial-mode). Supply an AP profile before start. |
| 4 | **Default bandwidth.** Stock reports 40 MHz and CedarMAC 20 MHz. This explains ten readings and five event stages. | Check fallback across role and country changes. Keep APSTA at 20 MHz and respect the [HT40 options](ht.md#association-and-fallback). |
| 5 | **Full rate setter while stopped.** Stock returns `ESP_FAIL` in three cases that CedarMAC accepts. | Keep pre-start support. Use the rate-only setter for portable code and recheck on the next SDK update. |

**Fixed and tested** — both bandwidth setters now return `ESP_ERR_INVALID_ARG`
for an inactive interface. Home-channel events retain the last reported
channel across Wi-Fi deinit and restore within one boot. By default, a
same-channel restart emits no redundant change.

## Results

The [complete comparison](../tests/idf_behavior/esp32.txt) records the
stock result first. A second result after `|` shows a difference.

| Observation | Count |
| --- | ---: |
| Calls made on both drivers | 364 |
| Same return and selected outputs | 347 |
| Different return codes | 4 |
| Same return code, different outputs | 13 |
| Stages with events on either driver | 31 |
| Same event sequence and selected fields | 24 |
| Same event order, different fields | 5 |
| Different event counts or order | 2 |

The original 319 paired calls and 22 event stages are unchanged. Starting
at `save20`, 45 more calls and nine event stages check saved settings,
restarts and rate setters. Both event-count differences occur in these
additional cases.

With [both AP options](../tests/idf_behavior/ap-compat.defaults) enabled,
350 of 364 calls matched and all 31 stages had the same event counts and
order. Five stages still differed in secondary-channel fields.

The application exercised 89 Wi-Fi functions on CedarMAC and 88 on stock.
Of the 88 shared functions, 4 differed in at least one case. Several
calls exercise the same function in different states. Matching an error
code alone says little about a feature's working behavior.

The ESP32 reference libraries lack a definition for `esp_wifi_get_csi_config()`
despite its declaration. Two calls to this getter, stopped and started,
are marked `SKIP` on stock and excluded from the 364 paired calls.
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
| Start SoftAP on channel 6 with default width | HOME_CHANNEL_CHANGE → AP_START → NETIF_UP | Same order, different secondary channel |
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

This option changes event delivery only. In a separate emulator check,
both `esp_wifi_get_channel()` and `esp_wifi_get_home_channel()` already
returned the final 20 MHz channel inside the first stock callback. The
callbacks do not establish whether the radio briefly used 40 MHz.

## Return codes and settings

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

The [SDK reference](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1600-L1628)
places both calls between initialization and start. The saved comparison
checks return codes. A separate emulator check used the fixed payloads
from the [radio test](../tests/radio_api.c). With the station running,
both drivers reported HT20 MCS 2, 6 Mbps and 1 Mbps in successive TX
completions after rate-only changes. The full setter returned success on
stock but left the reported rate unchanged. These are callback values.
Checking the transmitted rate requires a receiver.

The [host test](../tests/idf_driver_test.c) changes the rate while a
submission is pending. Its completion retains the original rate and the
next frame uses the new one. The AP and station settings stay independent.

The bandwidth getters report a configured width. In a separate three-boot
check with `CONFIG_CEDARMAC_HT40` and `CONFIG_CEDARMAC_AP_HT40` enabled,
both drivers accepted `WIFI_BW40` before start in STA-only and AP-only modes.
The idle station reported channel 1 without a secondary channel. The AP
reported channel 6 with a secondary channel above. These extra checks
are outside the table and do not measure negotiated link width.

### Initial mode

The [mode reference](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html#_CPPv417esp_wifi_set_mode11wifi_mode_t)
specifies STA by default. With SoftAP support, stock reported AP on blank
flash, with NVS disabled and after `esp_wifi_restore()`. With stock
`CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n` and CedarMAC `CONFIG_CEDARMAC_STA_ONLY=y`,
both reported STA in all three cases across five emulator boots.

Enable `CONFIG_CEDARMAC_IDF_DEFAULT_AP=y` for applications that configure
an AP without first calling `esp_wifi_set_mode()`. A saved mode takes
precedence. Restore returns to AP mode. CedarMAC still requires an AP
profile. In a separate test without one, stock started an open network
in the emulator and CedarMAC returned `ESP_ERR_WIFI_SSID`.

## Other differences from the guide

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
python tests/idf_behavior/run.py --repeat 5 --ap-compat
```

The second command enables the [two optional AP settings](../tests/idf_behavior/ap-compat.defaults)
in a separate build. It requires the stock results for the three initial
mode reads and the two explicit 20 MHz AP starts. Every other expectation
stays the same.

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
