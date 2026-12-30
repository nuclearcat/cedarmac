# ESP32-S2 (experimental)

The [passive monitor](monitor.md) and [standalone ESP-NOW](espnow.md) run
on the ESP32-S2, with [precise frame times](ranging.md). So does the
station, SoftAP, [CSI](csi.md) and the [ESP-IDF API](api.md), including
simultaneous station and AP, and [automatic light sleep](sleep.md#automatic-light-sleep).
IBSS, WDS, virtual APs and Bluetooth coexistence are not supported. The
build stops if you select them.

```sh
idf.py -B build-s2 -D IDF_TARGET=esp32s2 -D SDKCONFIG=build-s2/sdkconfig \
    -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.monitor.defaults;sdkconfig.s2.defaults" build
```

Use `sdkconfig.espnow.defaults` in place of the monitor file for ESP-NOW,
`sdkconfig.softap.defaults` for the access point, or leave it out for the
station.
The radio still uses ESP-IDF's `libphy.a`.

## What was checked

One ESP32-S2FNR2 (revision 0.0) with an ESP32-PICO-V3-02 about a desk
apart, channel 6, 2026-12-30:

- Monitor: 2,499 of 2,500 broadcast frames at 6 Mbps in 25 seconds.
- ESP-NOW transmit: 2,499 of 2,499 clear unicast frames acknowledged at
  1, 6 and 24 Mbps. The responder ran ESP-IDF's driver.
- Station: WPA2-CCMP, DHCP, HT20 and Block ACK in both directions with an
  ESP-IDF access point on the ESP32. Verified UDP echoes of 32 to 1,472
  bytes had no loss or corruption with TX A-MPDU (1,650), with modem sleep
  (780) and through the ESP-IDF API with both (480).
- Modem sleep: radio off 75% of the time with one echo per second, one
  missed beacon in 45 seconds.
- Light sleep: in 30-second windows with spaced and back-to-back echoes, the
  CPU slept 75% of the time at minimum modem sleep and 88% at maximum. All
  130 echoes returned in each window, as with light sleep blocked. Current
  was not measured.
- SoftAP: one ESP-IDF station on the ESP32 with WPA2-CCMP, DHCP, HT20 and
  A-MPDU both ways, with and without modem sleep on the client. Over seven
  minutes with the sleeping client, 6,510 verified echoes had no loss and
  30 TCP runs averaged 4.7 Mbps to the access point and 4.0 Mbps from it.
- Two SoftAP clients: the ESP32 and an OpenWrt router (MT7620, Linux
  mac80211) with simultaneous TCP and echoes. The router left and rejoined
  eight times while the ESP32 completed 1,395 echoes without loss.
- CSI: 67 to 69 legacy measurements per 7 seconds from ambient traffic on
  channel 11, as with ESP-IDF's driver on the same board. Both show 52
  active subcarriers and zeros at the center and band edges. As an HT20
  station it delivered 2,321 HT measurements in about 30 seconds, none
  malformed, with the same length and subcarrier shape as ESP-IDF's driver.
- ESP-IDF API: the [lifecycle test](../tests/idf_lifecycle.c) passed 12
  cycles with constant free heap. Four further rounds ran station and AP
  mode, a scan of the AP's channel, 100 ESP-NOW broadcasts, the monitor and
  CSI together.
- AP+STA: an ESP32-PICO-V3-02 with ESP-IDF's driver and the ESP32-S2 each
  joined the other's access point on channel 6. In 40 seconds all 1,000
  echoes from each side were intact, with ESP-NOW running both ways. The
  ESP32-S2 heard 744 clear broadcasts and 747 encrypted messages, none
  corrupted. TCP was slower than with ESP-IDF's driver on the same board:
  1.0 to 1.1 Mbps from the ESP32-S2 against 1.4 to 1.5, and 1.0 to 1.8 Mbps
  to it against 2.1 to 2.2. The cause is not known.
- Reconnecting with ESP-NOW active: with its AP absent, the AP+STA node made
  17 failed attempts without losing one of 100 broadcasts, then joined. A
  station searching all channels rejoined after each of four deliberate
  disconnections, with 1,000 echoes intact and encrypted ESP-NOW working
  again each time. An original ESP32 did the same over eight joins and
  2,000 echoes. With CedarMAC on both boards in AP+STA mode, all 2,750
  echoes were intact.

An access point that restarted within about a second used to go unnoticed,
and the station stayed associated without traffic. The station now checks
the link when the timestamp in the access point's beacons runs backward. An original
ESP32 noticed about a dozen restarts in a minute, both with and without
protected management frames, and reconnected by itself each time.

TCP over the same link, 160 MHz CPU, no sleep, 5-second runs. The access
point limits both drivers, so this is a comparison and not a maximum:

| | CedarMAC | ESP-IDF |
| --- | --- | --- |
| Up | 3.43-3.46 Mbps | 3.21-3.24 Mbps |
| Down | 4.52-4.86 Mbps | 4.30-4.32 Mbps |

CedarMAC ran without TX A-MPDU here. Enabling it gave 3.29 to 3.39 Mbps up.

The ESP-IDF API runs used a checkout older than v6.1.1. Its missing
`max_scan_ap_num` scan field was replaced with zero in the test copy.

Not checked: more than two SoftAP clients, other access points, WPA, WPA3,
protected management frames, roaming, HT40, longer runs, output power.

## USB console

ESP-IDF's USB console restarts the chip on certain RTS and DTR changes.
A serial program that raises them on opening the port can hold or reset
the board, which looks like a crash. Clear both before opening the port.

The USB console stops during light sleep, and the board can then no longer
be flashed over USB without its buttons. Hold an `ESP_PM_NO_LIGHT_SLEEP`
lock for some time after each boot, or while USB power is present.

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
| CSI length in the receive vector | byte 21 | byte 25 |
| CSI enable | bit 23 | also clears bit 21 and sets bit 22 |
| CSI channel filter control | in libphy | in ROM |
| Baseband watchdog, low-rate switch | in libphy | absent |

The layout came from comparing which registers same-named functions use in
the ESP-IDF v6.1 `libpp.a` for each chip. The public
[register description](https://github.com/esp-rs/esp-pacs/blob/main/esp32s2/svd/patches/wifi.yaml)
agrees for the receive, filter, interrupt and queue-state registers it
covers. A register snapshot of both drivers on the same board then showed
no unexplained differences in the configured words.

CedarMAC leaves the packet classifier at `0x150` to `0x1a0` unset. ESP-IDF
loads ARP, EAPOL and DHCP patterns there.
