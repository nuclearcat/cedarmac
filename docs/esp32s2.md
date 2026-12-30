# ESP32-S2 (experimental)

The [passive monitor](monitor.md) and [standalone ESP-NOW](espnow.md) run
on the ESP32-S2, with [precise frame times](ranging.md). Station, SoftAP
and the ESP-IDF API are not enabled for this chip yet. The build stops if
you select them.

```sh
idf.py -B build-s2 -D IDF_TARGET=esp32s2 -D SDKCONFIG=build-s2/sdkconfig \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.monitor.defaults;sdkconfig.s2.defaults" build
```

Use `sdkconfig.espnow.defaults` in place of the monitor file for ESP-NOW.
The radio still uses ESP-IDF's `libphy.a`.

## What was checked

One ESP32-S2FNR2 (revision 0.0) with an ESP32-PICO-V3-02 about a desk
apart, channel 6, 2026-12-30:

- Monitor: 2,499 of 2,500 broadcast frames at 6 Mbps in 25 seconds.
- ESP-NOW transmit: 2,499 of 2,499 clear unicast frames acknowledged at
  1, 6 and 24 Mbps. The responder ran ESP-IDF's driver.

Not checked: ESP-NOW reception by an application, encryption, HT rates,
aggregation, CSI, sleep, channel changes under load, output power.

## Differences from the original ESP32

[`wmac_layout.h`](../components/cedarmac_hw/include/wmac_layout.h) holds
both register layouts. The base address is `0x60033000`. Transmit queue
parameters and the key table keep their offsets. Other blocks moved.

| | ESP32 | ESP32-S2 |
| --- | --- | --- |
| Receive vector before the frame's status word | 24 bytes | 32 bytes |
| Signal power, first vector byte | dBm + 96 | signed dBm |
| Block ACK entry spacing | `0x20` | `0x24` |
| Pause request / busy bits | `0x17ff` / `0x2000` | `0xff1000` / `0x6000` |
| Automatic response rates | 8 words at `0x400` | also `0x41c` to `0x444`, skipping `0x418` |
| Baseband watchdog, low-rate switch | in libphy | absent |

The layout came from comparing which registers same-named functions use in
the ESP-IDF v6.1 `libpp.a` for each chip. The public
[register description](https://github.com/esp-rs/esp-pacs/blob/main/esp32s2/svd/patches/wifi.yaml)
agrees for the receive, filter, interrupt and queue-state registers it
covers. A register snapshot of both drivers on the same board then showed
no unexplained differences in the configured words.

CedarMAC leaves the packet classifier at `0x150` to `0x1a0` unset. ESP-IDF
loads ARP, EAPOL and DHCP patterns there.
