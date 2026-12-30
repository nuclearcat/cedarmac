# ESP32-S3 and ESP32-C3 (experimental)

Station, SoftAP, simultaneous station and AP, [ESP-NOW](espnow.md),
[passive monitor](monitor.md), [CSI](csi.md) and the [ESP-IDF API](api.md)
run on both chips, with [precise frame times](ranging.md). IBSS, WDS,
virtual APs and Bluetooth coexistence are not supported. The build stops if
you select them. Automatic light sleep has not been tried.

```sh
idf.py -B build-s3 -D IDF_TARGET=esp32s3 -D SDKCONFIG=build-s3/sdkconfig \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.monitor.defaults;sdkconfig.usb-jtag.defaults" build
```

Use `esp32c3` for the ESP32-C3. Replace the monitor file as described for
the [ESP32-S2](esp32s2.md). `sdkconfig.usb-jtag.defaults` puts the console
on the chip's built-in USB port. Leave it out for a board with a serial
adapter. The radio still uses ESP-IDF's `libphy.a`.

## What was checked

One LilyGO T-Embed CC1101 (ESP32-S3) and one ESP32-C3 (revision 0.4) on a
desk, channel 6, ESP-IDF v6.1.1, 2026-12-30.

The [paired test](../tests/wifi_pair.py) ran with CedarMAC on one chip and
ESP-IDF's driver on the other, then with the roles exchanged. These cases
passed on both chips: `all`, `vendor`, `stats`, `netif`, `peer-stats`,
`key-split`, `multi-scan`, `ofdm`, `carrier`, `pmf`, `wpa3`, `offchannel`,
`disconnect`, `csa`, `power`, `wake`, `quality` and `ht-burst`. The last
one needs `sdkconfig.burst.defaults` on the reference board.

- ESP-NOW with [ranging](ranging.md#two-boards-with-their-own-clocks): 750 of
  750 pings acknowledged, answered and timed at 6 Mbps.
- [SoftAP A-MPDU](softap.md#sending-a-mpdus) receive and transmit, against an
  ESP-IDF station.
- CSI: about 700 measurements per chip and frame type in 14 seconds, none
  malformed. 6 Mbps frames gave 128 bytes with 52 active subcarriers. MCS0
  frames gave 256 bytes with 108.
- [Lifecycle test](../tests/idf_lifecycle.c): 12 cycles with constant free
  heap on both chips.

In one session on the ESP32-C3, two consecutive scans returned an error
immediately. The code was not recorded. It has not happened again and the
cause is not known.

Not checked: throughput, more than one SoftAP client, other access points,
roaming, HT40, light sleep, long runs.

## Differences from the ESP32-S2

Both chips share one register layout, `WMAC_LAYOUT_S3` in
[`wmac_layout.h`](../components/cedarmac_hw/include/wmac_layout.h). Only the
internal RAM window for DMA differs. The base address is `0x60033000`.

| | ESP32-S2 | ESP32-S3 and ESP32-C3 |
| --- | --- | --- |
| Receive vector before the frame's status word | 32 bytes | 44 bytes |
| Transmit PHY block | 60 bytes per queue | 76 bytes per queue, at `0x12f8` |
| Rate of RTS and other frames around a transmission | automatic | set per frame |
| Departure time of the chip's own ACK | none | in the receive vector |
| CSI length in the receive vector | byte 25 | byte 29 |
| Metadata before each A-MPDU member | 4 bytes: length, empty delimiters at bit 12, sequence number at bit 24 | 8 bytes: length and sequence number at bit 16, then the empty delimiters |

Two steps have no counterpart on the older chips:

- `phy_wifi_enable_set(1)` connects the baseband to the MAC. Without it the
  radio starts normally and receives nothing.
- `esp_phy_modem_init()` reserves memory for PHY registers that are lost when
  the radio powers down. Without it the first start works. After a restart
  the ESP32-C3 then received about 50 dB less.

With the older chips' A-MPDU metadata the MAC gives up each aggregate with
completion status 4, code 1. Individual frames still get through, so the
only symptom is `TX Block ACK missing` in the log and lower throughput.

The layout came from comparing which registers same-named functions use in
the ESP-IDF v6.1 `libpp.a` for each chip, and from register snapshots of both
drivers on the same board.

ESP-IDF's driver on an associated ESP32-C3 passed on only 3 or 4 of 40
beacons to its promiscuous callback, with either driver on the access point.
Do not use it to count a peer's beacons.
