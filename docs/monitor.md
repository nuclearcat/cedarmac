# Passive reception on the original ESP32

Use a test network you control. The example listens on one 20 MHz
channel and reports only counts. It has no network interface, credentials,
DHCP, packet storage or transmit path. The receiver uses a fourth
hardware filter bank with no address or automatic acknowledgment enabled.

With the ESP-IDF API you can set filters and register a callback after
`esp_wifi_init()`. Delivery can only be enabled while Wi-Fi is running.
Stop disables delivery. The callback and filters persist until deinit.

## Build and test

In the project root, activate ESP-IDF and use a separate build directory.
In menuconfig select **Component config → CedarMAC Wi-Fi → Monitor channel**. The
default is 6. Choose the channel of your test AP, in the range 1–13 where
permitted, and check the flash mode for your board.

```sh
cedarmac_monitor_build() {
    idf.py -B build-monitor -D SDKCONFIG="$PWD/sdkconfig.monitor" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.monitor.defaults" "$@"
}
cedarmac_monitor_build menuconfig
cedarmac_monitor_build build
cedarmac_monitor_build -p /dev/ttyUSB0 -b 115200 flash
python tests/monitor_serial.py -p /dev/ttyUSB0
```

The [checker](../tests/monitor_serial.py) resets the board and requires
two reports with increasing counts. A quiet channel can time out. It
rejects unexpected packet types, network startup, resets and radio faults.
Use `--log PATH` to check a saved log without touching the board.
Flash the regular build to return to the station.

## Application interface

The [standalone example](../main/main.c) calls
`cedarmac_monitor_start(channel)`, then registers a callback and enables
reception. In a station, AP or combined build enable
`CONFIG_CEDARMAC_PROMISCUOUS` and use the normal CedarMAC start function.
The APIs below are declared in ESP-IDF's
[`esp_wifi.h`](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html#_CPPv424esp_wifi_set_promiscuousb).
The [implementation](../components/cedarmac/promiscuous.c) is local.

| Calls | Behavior |
| --- | --- |
| `esp_wifi_set_promiscuous_rx_cb` | Register one callback. Pass `NULL` to remove it. |
| `esp_wifi_set_promiscuous`, `esp_wifi_get_promiscuous` | Enable or query the requested state. Delivery starts disabled. |
| `esp_wifi_set_promiscuous_filter`, `esp_wifi_get_promiscuous_filter` | Default to management and data. Select MPDU or A-MPDU for more specific data filtering. |
| `esp_wifi_set_promiscuous_ctrl_filter`, `esp_wifi_get_promiscuous_ctrl_filter` | Also enable `WIFI_PROMIS_FILTER_MASK_CTRL` in the main filter. The default subtype mask is zero. |

Enabling delivery allocates one callback buffer (4,124 bytes on the
test ESP32). If allocation fails, `esp_wifi_set_promiscuous(true)`
returns `ESP_ERR_NO_MEM` and delivery stays disabled. The radio task
reuses this buffer across frames. It releases the buffer when it
applies a disable request or stops, after any callback has returned.
Re-enabling before it applies the change reuses the allocation.

Keep callbacks short. The high-priority radio task calls
`wifi_promiscuous_cb_t` once per selected MPDU. Treat the buffer as
read-only. Its lifetime ends when the callback returns. A setter can
run while a previous callback is finishing. The task applies changes to
the hardware filter on its next pass. Use counters or a bounded queue
for application work.

Monitoring follows the current channel, including channel changes during
station discovery. It suspends station modem sleep and scan backoff.
Disabling monitoring resumes the requested power policy. Removing only
the callback leaves the receiver enabled. AP and combined builds already
keep the radio awake.

## Packet contract

- Read the public `wifi_pkt_rx_ctrl_t` fields before using any payload.
  For data, management and control frames, `sig_len` includes the four
  FCS bytes. The original ESP32 verifies and strips the FCS, so CedarMAC
  recomputes it over intact frames.
- `timestamp` is the low 32 bits of the radio's microsecond timestamp.
  It wraps, can be zero at startup and can repeat across separate frames.
  This also occurred on the ESP-IDF reference. A-MPDU members share one
  timestamp. Use a separate counter when a unique record ID is needed.
- A zero `sig_len` means metadata only. This includes miscellaneous
  reports and protected frames whose integrity trailer the hardware
  removed. CedarMAC does not publish a decrypted payload in that case.
  Only frames with a usable DMA header reach the callback. The receiver
  does not synthesize miscellaneous PHY-only reports.
- The receiver drops incomplete DMA records and failed status reports.
  Explicit `WIFI_PROMIS_FILTER_MASK_FCSFAIL` requests return
  `ESP_ERR_NOT_SUPPORTED`. `WIFI_PROMIS_FILTER_MASK_ALL` includes the
  supported packet classes. It cannot recover corrupt frames.
- The DMA limit is 8,192 bytes per completion plus a 24-byte vector.
  A callback carries at most 4,095 bytes including the FCS. Under load
  the radio can miss frames, especially if callbacks block.

## Verification

The [host tests](../tests/promiscuous_test.c) compile against ESP-IDF's
public types. They check filters, control headers, unaligned vectors,
all data lengths from 28 through 4,095 bytes, FCS residue, aggregate
boundaries, protected metadata and isolation from both network roles.
The [link check](../cmake/verify_wifi.cmake) rejects transmit and WPA
components in the standalone image.

On an ESP32-PICO-D4, a standalone test cycled through management,
control, data, all types, disabled delivery and a removed callback.
The three individual filters each delivered their selected class only.
Both disabled phases delivered zero frames. A stock ESP-IDF v6.1.1
reference on the same board confirmed the default masks, the receive
filter registers and the 96 dB RSSI bias. The PHY supplies the noise
floor separately, in quarter dBm.

With a WPA2 station attached, an 11-second monitor window delivered
227 management and 344 data reports. Of those, 171 were metadata only.
All 120 mixed-size echo requests received replies, and the PHY sleep
counter stayed unchanged between reports. After disabling delivery,
maximum modem sleep resumed and 10 of 10 spaced requests received replies.
One power transition lacked confirmation. The station recovered without
rejoining. Attached AP and combined builds have compile and host coverage.
