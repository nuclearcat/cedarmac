# CedarMAC benchmarks

ESP32 · ESP-IDF v6.1.1 · 2.4 GHz

[Build size](#firmware-size-and-ram) · [TCP and UDP](#throughput-and-heap) · [Build options](#optional-features) · [Sleep](#sleep-and-packet-delivery) · [Reconnect](#reconnection-and-roaming) · [ESP-NOW](#esp-now) · [Reproduce](#reproduce-the-tests)

| Question | Measured result |
| --- | --- |
| How much flash can a station save? | The four-buffer station saved **217,744 bytes (32.7%)** versus stock in the ESP-IDF station example at `-Os`. |
| What changes in RAM? | The four-buffer station used **28,104 fewer bytes of IRAM** and **9,484 more bytes of static DRAM** than stock. |
| How fast was the downlink? | **20.02 Mbit/s** median TCP on the four-buffer station and **19.39 Mbit/s** on stock in a five-run hardware test. The ranges overlapped. |
| How much heap did station-only mode free? | **31,596 bytes** after DHCP versus full CedarMAC, with four receive buffers and `-Os`. |

We measured throughput and packet delivery over the air on [ESP32 boards](TESTING.md).
Image sizes and static RAM come from builds of Espressif’s unchanged example.
The tests use different applications and revisions. Compare drivers within
each test. All memory figures are in bytes.

## Firmware size and RAM

All six builds use the [ESP-IDF station example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/getting_started/station),
`-Os` and 4 MB DIO flash. Stock uses Espressif’s Wi-Fi driver with SoftAP
disabled by default. The other four builds use CedarMAC `d8d06fe`.

| Driver and configuration | App image | Static DRAM | IRAM |
| --- | ---: | ---: | ---: |
| Stock ESP-IDF | 666,464 | 36,906 | 81,231 |
| Stock ESP-IDF with SoftAP | 720,400 | 37,090 | 81,319 |
| Full CedarMAC | 524,880 | 74,120 | 53,179 |
| CedarMAC station, 10 buffers | 448,720 | 65,278 | 53,127 |
| CedarMAC station, 4 buffers | 448,720 | 46,390 | 53,127 |
| CedarMAC station, 4 buffers, RX in IRAM | 449,536 | 46,390 | 61,011 |

The image includes padding and excludes the bootloader and partition table.
DRAM and IRAM come from the link map. Static DRAM includes the receive ring.
The [station-only build](docs/integration.md#station-only-build) omits SoftAP,
APSTA, ESP-NOW and several diagnostic APIs.

- Reducing [receive buffers](docs/integration.md#receive-buffers) from ten
  to four saved 18,888 bytes of static DRAM. The smaller ring can hold
  one maximum-size receive completion before it needs draining, down from three.
- Moving the [receive path into IRAM](docs/integration.md#instruction-ram)
  cost 7,884 bytes of IRAM and 816 bytes in the app image. RX and TX
  placement are independently configurable.

See [the compiler comparison](docs/integration.md#compare-build-sizes)
for `-Og`, `-O2` and commands to reproduce the results.

## Throughput and heap

Two M5StickCs ran the [paired station test](tests/footprint/README.md)
before `d8d06fe` moved the full driver's callback buffer to the heap.
A stock WPA2 AP sent data to a 160 MHz station on channel 1 at HT20.
Power saving was off. The socket reader ran on CPU 1.

| Build | Station | Free after DHCP | Minimum free through traffic | TCP Mbit/s | UDP missing / accepted |
| --- | --- | ---: | ---: | ---: | ---: |
| `-Os` | Stock ESP-IDF | 219,416 | 190,028 | 19.39 | 0 / 24,997 |
| `-Os` | Full CedarMAC | 180,372 | 152,960 | 17.28 | 0 / 25,000 |
| `-Os` | CedarMAC station, 4 buffers | 211,968 | 185,796 | 20.02 | 0 / 25,000 |
| `-O2` | Stock ESP-IDF | 219,292 | 189,868 | 17.89 | 0 / 24,986 |
| `-O2` | Full CedarMAC | 180,236 | 153,996 | 19.04 | 0 / 25,000 |
| `-O2` | CedarMAC station, 10 buffers | 192,996 | 165,620 | 19.57 | 0 / 25,000 |
| `-O2` | CedarMAC station, 4 buffers | 211,816 | 184,448 | 19.70 | 0 / 24,988 |

TCP and internal heap figures are [medians of five runs](docs/integration.md#station-heap-and-throughput).
The minimum includes startup, association and traffic.
The largest free block was 110,592 bytes in every profile.
Stock had 7,448 more bytes free after DHCP than the four-buffer `-Os` station.

- **TCP** measures payload delivered to the receiving socket. At `-Os` the
  four-buffer station ranged from 18.67 to 20.62 Mbit/s and stock from
  17.63 to 20.00 Mbit/s. Every run also required a reconnect and a second
  TCP transfer.
- **UDP** counts missing unique datagrams at a 16 Mbit/s target. Each
  profile attempted 25,000 sends of 1,200 bytes. The denominator counts
  successful socket sends. All profiles also received every accepted
  datagram at 8 Mbit/s.
- **Reader placement.** Moving the four-buffer `-Os` reader from CPU 0 to CPU 1
  raised median TCP from 10.44 to 20.02 Mbit/s. High-rate UDP losses
  fell from 309 of 25,000 to zero. [Queue diagnostics](docs/integration.md#where-to-run-the-receiver)
  traced the missing packets to a full lwIP socket queue.

## Optional features

On two M5StickC Plus2 boards, removing 802.11r Fast Transition (FT) and
WPA3-Personal authentication (SAE) saved **52,656 bytes of flash** and
freed **272 bytes of heap** versus the four-buffer station. Reducing the
receive ring from ten to four freed **18,820 bytes of heap**.

<details>
<summary>Eight station profiles, three hardware runs each</summary>

The [protocol comparison](docs/integration.md#station-protocol-costs)
used `72454da` and its parents, `-Os`, a 240 MHz stock WPA2 AP and a
160 MHz station with the socket reader on CPU 1. Heap is median free
internal memory after DHCP. TCP is median received Mbit/s.

| Profile | App image | DRAM | IRAM | Heap | TCP Mbit/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| `stock-os-core1` | 668,128 | 42,442 | 79,327 | 219,828 | 14.00 |
| `full-os-core1` | 510,736 | 83,720 | 51,275 | 180,332 | 22.28 |
| `sta10-os-core1` | 436,880 | 70,798 | 51,223 | 193,252 | 22.31 |
| `sta4-os-core1` | 436,880 | 51,910 | 51,223 | 212,072 | 22.72 |
| `sta4-noft-os-core1` | 426,224 | 51,910 | 51,223 | 212,328 | 21.07 |
| `sta4-nosae-os-core1` | 395,424 | 51,894 | 51,223 | 212,088 | 22.04 |
| `sta4-compact-os-core1` | 384,224 | 51,894 | 51,223 | 212,344 | 21.00 |
| Compact prebuilt | 384,560 | 51,886 | 51,223 | 212,352 | 23.64 |

The stations received all 179,977 accepted UDP datagrams across the 8 and
16 Mbit/s trials. The AP rejected 23 high-rate sends in the SAE-free profile with FT
enabled. The short runs do not establish a speed benefit from removing
either protocol.

</details>

Disabling SAE also excludes WPA2/WPA3 transition networks. Choose
[station options](docs/integration.md#station-only-build) for the APs
the device needs to join.

| Option enabled | App image change | Static DRAM change | IRAM change | Test application |
| --- | ---: | ---: | ---: | --- |
| [NVS profile storage](docs/integration.md#compare-build-sizes) | +2,176 | 0 | 0 | Full driver, ESP-IDF station example at `-Og` with NVS already linked |
| [Classic scheduler](docs/integration.md#optional-classic-scheduler) | +13,776 | +768 | +3,888 | Full paired Classic test with station recorder |
| [Station recorder](docs/api.md#station-incident-recorder) | +1,728 | +2,808 | 0 | Full paired Classic test with scheduler, 32 entries and serial commands |
| [Automatic light sleep](docs/sleep.md#automatic-sleep-results-on-the-m5stickc) | +688 | +16 | 0 | Power management and tickless idle already enabled |
| [AirKiss](docs/smartconfig.md#use-in-your-application) | +1,408 | 0 | 0 | ESP-IDF SmartConfig example at `-O2` with ESPTouch enabled |

Each row comes from a separate pair of builds. Measure the combined
cost in your application.

## Sleep and packet delivery

Both drivers ran with [maximum modem sleep](docs/sleep.md#hardware-comparison)
on the same ESP32-PICO-D4 and WPA2 AP at HT20. Beacons arrived every
102.4 ms. Each run returned all ten spaced pings.

| Driver | Listen interval in beacons | PHY off / elapsed | Longest nap |
| --- | ---: | ---: | ---: |
| Stock | 1 | 25.20 / 30.00 s | 95.8 ms |
| CedarMAC | 1 | 22.53 / 30.11 s | 93.4 ms |
| Stock | 10 | 28.68 / 30.00 s | 996.5 ms |
| CedarMAC | 10 | 28.93 / 32.42 s | 1,014.2 ms |

Longer intervals can delay delivery. In a separate CedarMAC trial with
a requested 50-beacon interval, five round trips took 309–4,736 ms.
[Automatic light sleep](docs/sleep.md#automatic-sleep-results-on-the-m5stickc)
also passed ten pings per policy on both drivers. Sleep counts and PHY
timings do not measure current. [Battery measurements](TODO.md#power-measurements-to-collect)
remain pending.

| Workload | Observed delivery |
| --- | --- |
| [HT20 bursts on two boards](docs/sleep.md#paired-ht20-burst-test) | 720/720 replies with sleep off and 720/720 with maximum sleep. [Loss on an external AP](docs/sleep.md#packet-loss-after-joining) remains open. |
| [SoftAP downlink](docs/softap.md#paired-downlink-tests) | 72/72 multicast datagrams arrived with unicast conversion. An 8 kbit/s limit admitted 6/16 packets in each of four runs. Removing it restored 16/16. |
| [Bluetooth LE coexistence](docs/integration.md#two-board-ble-test) | 1,440/1,440 Wi-Fi echoes with one BLE connection. [Classic Bluetooth](docs/integration.md#classic-bluetooth) still disrupts Wi-Fi. |

## Reconnection and roaming

Two M5StickC Plus2 boards ran the [timer wake test](docs/sleep.md#reproduce-the-timer-test).
Times cover connect through DHCP, excluding boot, sleep and provisioning.
Both drivers answered 35/35 pings. These are individual observations.

| Join | CedarMAC (ms) | ESP-IDF (ms) | CedarMAC channels visited |
| --- | ---: | ---: | ---: |
| Cold, channel 6 | 1657 | 1952 | 6 |
| Manual light sleep, twice | 1657, 1676 | 1102, 1102 | 6, 6 |
| Deep sleep, still on 6 | 1108 | 1352 | 1 |
| Deep sleep, AP moved from 6 to 1 | 1806 | 1442 | 7 |
| Deep sleep, still on 1 | 1069 | 1322 | 1 |
| Deep sleep, AP moved from 1 to 6 | 1666 | 1952 | 6 |

The CedarMAC station tried the saved channel first. On a separate
[roaming test](docs/scan.md#roaming), the gap between replies was
150.5 ms on the same channel and 257.6 ms across channels. Both include
AP restart and probe timing. See the [FT-PSK](docs/scan.md#80211r-fast-bss-transitions)
and [FT-SAE](docs/scan.md#ft-sae) runs for protected handoffs.

## ESP-NOW

Two M5StickCs exchanged ESP-NOW messages while connected over WPA2.
Each [scheduled window trial](docs/espnow.md#connected-window-results)
measured five event gaps and six echoes. Both drivers completed 12 echoes
and 20 pings on one lease each.

| Station | Modem sleep | Window / interval | Event gaps | Slowest echo |
| --- | --- | --- | --- | --- |
| CedarMAC | Minimum | 20 / 100 ms | 102.4–102.5 ms | 9.7 ms |
| ESP-IDF v6.1.1 | Minimum | 20 / 100 ms | 100.9–104.0 ms | 8.3 ms |
| CedarMAC | Maximum | 60 / 200 ms | 204.8–205.3 ms | 8.6 ms |
| ESP-IDF v6.1.1 | Maximum | 60 / 200 ms | 200.1–200.6 ms | 6.8 ms |

The [delivery tests](docs/espnow.md#board-results) also cover packet
sizes, encryption, retries and broadcasts. In one broadcast run without
retries, CedarMAC received 74/78 messages and stock received 76/78.

## Reproduce the tests

Run from the CedarMAC root with an unpatched ESP-IDF v6.1.1 environment
active. Use a new output directory for each build comparison.

### Build sizes without a board

```sh
python tools/station_sizes.py build-size --optimization size
python tools/station_sizes.py build-perf --optimization perf
python tools/station_sizes.py build-default --optimization debug
```

The [comparison script](tools/station_sizes.py) exports the station
example from the SDK’s Git checkout and checks the selected driver,
compiler settings and linked archives.

### Two ESP32 boards

Follow the [paired test setup](tests/footprint/README.md#run) to flash
the stock AP and a station profile. Flashing replaces the firmware on
both boards. Adjust the ports to match your hardware.

```sh
python tests/footprint/run.py --station /dev/ttyUSB0 --ap /dev/ttyUSB1 --runs 5 --json
```

Keep board positions, channel, AP and power settings fixed. Compare
`stock-os-core1`, `full-os-core1` and `sta4-os-core1` for the five-run
size-optimized test. Use `--runs 3` for the eight-profile comparison.

### Laptop to ESP32

Enable the [iPerf 2 receiver](docs/guide.md#benchmark-laptop-to-esp32-throughput)
in the standalone station build. Use a trusted subnet. The receiver opens
TCP and UDP port 5001 for 180 seconds after DHCP. Close the serial monitor
and install iPerf 2 on the laptop.

```sh
python tools/benchmark.py -p /dev/ttyUSB0 --seconds 6 --repeat 3 --udp-size 1200 --udp-mbps 8 16
```

The runner resets the board, checks both ends of each transfer and reports
median throughput, pooled UDP loss and per-run jitter. Keep logs with private
network details local. A laptop using Wi-Fi shares airtime with the station.
The [earlier HT20 comparison](docs/ht.md#matched-ht20-check) and
[radio tests](docs/radio.md#controlled-tests) document older firmware.

[Back to CedarMAC](README.md) · [Features](FEATURES.md) · [Roadmap](ROADMAP.md)
