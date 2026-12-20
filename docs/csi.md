# Channel State Information

Enable `CONFIG_CEDARMAC_CSI` to report the original ESP32's frequency
response estimates in a station, SoftAP, combined, monitor or ESP-NOW
build. Acquisition starts disabled. It keeps the radio awake while
enabled. The driver returns to the requested power policy when the
last feature that needs continuous reception is disabled.

With the ESP-IDF API you can register the callback after
`esp_wifi_init()`. Start Wi-Fi before configuring or enabling CSI.
Stopping Wi-Fi disables acquisition and keeps the callback and settings
until deinit. Enable acquisition again after a restart if needed.

## Application example

After the selected CedarMAC start function succeeds, register a
callback and enable acquisition. This example counts measurements
with at least one valid sample. The callback runs on the radio task.
Copy any samples you need before returning and do further work on a
lower-priority task.

```c
#include "esp_wifi.h"
#include <stdatomic.h>

static atomic_uint measurements;

static void measure(void *ctx, wifi_csi_info_t *info)
{
    unsigned offset = info->first_word_invalid ? 4 : 0;
    if (info->len >= offset + 2) {
        atomic_fetch_add((atomic_uint *)ctx, 1);
    }
}

static void start_measurement(void)
{
    wifi_csi_config_t config;
    ESP_ERROR_CHECK(esp_wifi_get_csi_config(&config));
    config.dump_ack_en = false;
    ESP_ERROR_CHECK(esp_wifi_set_csi_rx_cb(measure, &measurements));
    ESP_ERROR_CHECK(esp_wifi_set_csi_config(&config));
    ESP_ERROR_CHECK(esp_wifi_set_csi(true));
}
```

Use `esp_wifi_set_csi(false)` to stop and
`esp_wifi_set_csi_rx_cb(NULL, NULL)` to remove the callback.
Keep the callback context alive until any call in progress has returned.
The radio worker applies configuration between receive batches.
At least one training field must be selected. The manual shift range
is 0–15. Channel filtering, training field merging and ACK reception
are configurable.

## Data format and limits

- `buf` holds signed 8-bit pairs, imaginary part first. The hardware
  supplies legacy, HT and optional STBC training fields in that order.
  See [Espressif's CSI table](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-vendor-features.html#wi-fi-channel-state-information)
  for field order, subcarrier indices and end padding.
- The driver reports one estimate per received PPDU. For an aggregate,
  radio metadata describes the first MPDU and includes the member count.
  An ACK has no transmitter address and uses `UINT16_MAX` for `rx_seq`.
- When `first_word_invalid` is true, skip the first four bytes.
  CedarMAC clears them. It also clears end padding when the hardware
  reports an unaligned length. No channel estimate is synthesized
  from RSSI or for a 1 Mbit/s frame.
- The callback gets addresses, sequence number, radio metadata and
  a temporary copy of the samples. CedarMAC leaves `hdr` and `payload`
  null and `payload_len` zero. Decrypted data stays in the regular
  receive path. Treat channel measurements and addresses as private.
- The [DMA parser](../components/cedarmac/csi.c) reads the estimate length from the
  receive vector, checks the status location, and restores the normal
  packet layout before other consumers run. On the ESP32-PICO-D4 the
  first sample word can contain the actual receive status. The parser
  validates the repeated frame length before using that word.
  [Host tests](../tests/csi_test.c) cover both layouts, truncated DMA
  buffers and three-descriptor aggregates up to 612 extra bytes.

## Two-board test

Follow the [ESP-NOW setup](espnow.md#two-board-test) with a separate
build directory and replace `sdkconfig.espnow.defaults` with
`sdkconfig.csi.defaults` for the CedarMAC board. The same ESP-IDF
reference firmware works on the second board. After checking which
USB port belongs to each device, run

```sh
python tests/espnow_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1 --rates --csi
```

The [test receiver](../tests/csi_check.c) correlates each measurement
with the peer, destination and receive timestamp. It checks for
nonzero samples after the validity offset and confirms that the
measurement callback has no packet contents. The test compares the
following lengths in bytes, then resets both boards.

| Acquisition | 1 Mbit/s | 6 Mbit/s | HT20 MCS0, long or short GI |
| --- | ---: | ---: | ---: |
| All fields | 0 | 128 | 256 |
| Legacy only | 0 | 128 | 128 |
| HT only | 0 | 0 | 128 |
| Manual scale | 0 | 128 | 256 |
| Disabled | 0 | 0 | 0 |

Two M5StickC boards passed all 80 encrypted CSI cases. On the same
receiver Espressif's driver returned the same default lengths and
first-word flag. The test does not establish numerical identity of
samples taken at different times. HT40 and STBC layouts have host
coverage only.

A separate WPA2 station run returned 120 of 120 laptop pings with CSI
enabled and recorded 133 HT measurements including 12 aggregates.
It also observed 67 ACKs with ACK reception enabled. After disabling
acquisition, maximum modem sleep resumed and the station returned
10 of 10 spaced pings.

In combined mode, the SoftAP interface exchanged all 236 test messages
with the second board while monitoring was active. The station returned
120 of 120 laptop pings and received three gateway replies. The test
used the AP address for ESP-NOW and had no associated AP clients.
