# ESP32 radio and transmit timing

The throughput and timing experiments cover the earlier b/g implementation.
The [startup register check](#startup-register-check) uses the standalone
CedarMAC driver. See the
[802.11n experiments](ht.md) for HT rates, guard intervals, Block ACK
and the newer lwIP and receiver settings.

The largest repeatable problem on this ESP32-PICO-D4 was the transmit path.
The station sent even its TCP acknowledgements at the AP's lowest basic rate
(1 Mbps here). Multiple hardware queues contended with identical backoff,
and the driver released a frame on DMA completion without finding out
whether its receiver acknowledged it.

## What the Espressif driver does

I inspected the Xtensa call sites in the local ESP-IDF v6.1.1 checkout
(`051e4c4eb20`) and measured the same functions on the board. A temporary
stock station used linker wrappers to count calls and read queue status.
The normal [link check](../cmake/verify_wifi.cmake) excludes the stock MAC
and supplicant libraries. Both builds use Espressif's PHY and RTC libraries.
The observations below apply to the original ESP32 and this library revision.

| Path | Stock behavior on this board | Station behavior |
| --- | --- | --- |
| Boot | One call to `register_chipv7_phy` with `PHY_RF_CAL_FULL` | Keep `esp_phy_enable(PHY_MODEM_WIFI)` and leave PHY calibration storage disabled by default. |
| Channel switch | `chm_phy_change_channel` reaches `chip_v7_set_chan_nomac`. It brackets MAC restart with AGC disabled. | Keep that AGC sequence. Give the MAC 32 µs to stop and poll at 2 µs intervals with a 10 ms limit. |
| Noise floor | `pm_tbtt_process` calls `pm_noise_check`, which runs `noise_check_loop(1, 1)` and reads the floor. | Schedule those calls on the radio task while associated. |
| Transmit power | `lmacProcessTxComplete` calls `tx_pwctrl_background(1, 0)` every fifth eligible completion callback. | Change the interval from four successful slots to five completion batches. Keep the configured power limit. |
| Receive sensitivity | No calls to `set_rx_sense` during the measured transfers. The hardware auto-ACK rate table matched the one in [the register setup](../components/cedarmac_hw/wmac.c). | Leave gain, sensitivity and auto-ACK rates alone. |

The calibration path is in `components/esp_phy/src/phy_init.c` in ESP-IDF.
With the [project defaults](../sdkconfig.defaults), the no-storage branch
explicitly requests full calibration. See [Espressif's RF calibration guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-guides/RF_calibration.html).
The separate periodic PLL timer in this IDF source excludes the original
ESP32. Its PHY can reach `wifi_track_pll_cap` through `tx_pwctrl_background`.
No periodic full calibration or forced AGC cycling was added.

In one awake b/g trace there were 4,946 completion callbacks, 989 power
checks, 97 noise checks, nine AGC disable/enable pairs and one full
calibration. The floor read −96 dBm. A longer repeat recorded 6,599
completions and 1,319 power checks. Both measured about 307.2 ms between
noise checks. For an awake station this is the first whole multiple of the
beacon interval greater than 256 time units (TU). Each TU is 1,024 µs, so a
100 TU AP gives three intervals. CedarMAC uses a monotonic task deadline and
can run slightly late. The stock check is synchronized to beacon timing.

## Startup register check

On an ESP32-PICO-D4, two test builds sampled 57 configuration words at
byte offsets from `0x3ff73000`. The ESP-IDF v6.1.1 build started an
unassociated station with RAM storage and power save disabled. The
CedarMAC build sampled the same words after peripheral reset and again
after [MAC setup](../components/cedarmac_hw/wmac.c), before enabling RX.
Neither test needed network credentials. The samples excluded MAC addresses,
key material and packet data.

- Both DMA windows use limits `0x3ffae000` and `0x400a0000`. The
  [register test](../tests/wmac_test.c) also checks every response byte
  in the eight words at `0x400` through `0x41c`.
- The idle ESP-IDF station left all eight transmit antenna words at zero.
  CedarMAC sets the selected slot's antenna field when
  [launching a frame](../components/cedarmac/tx_dma.c). Startup leaves these words alone.
- At startup CedarMAC uses receive policy `0x7045` at offsets
  `0xd8` through `0xe4` and `0x81400000` at `0x114`. The idle ESP-IDF
  values were `0x7065` and `0x81b00000`. The effect of those differences
  is unverified.
- The [passive monitor](monitor.md) controls bank 3 separately. The
  ESP-IDF v6.1.1 reference in null mode changed offset `0xe4` to
  `0xf0e0` while listening and `0x700f` on disable. At `0x104`, bits
  23–31 selected control subtypes 7–15. CedarMAC keeps the station and
  AP banks and their automatic responses independent of this filter.
- The other differences were the interrupt mask at `0xc40` and timestamp
  control at `0x205c`. CedarMAC starts its timestamp counter during setup
  and enables interrupts only after installing the handler and RX queue.
- With [two SoftAP SSIDs](softap.md#two-virtual-softap-networks), the
  hardware supplies each transmitted beacon's timestamp. Before the first
  beacon, `wmac_pair_tsf()` restarts bank 1 at zero and loads a half-period
  offset into bank 0 through `0x2024`, `0x2028` and bit 6 of `0x2010`.
  The order matters. On the Plus2, loading the offset before starting
  bank 0 left both counters at the same phase on the air.

The [ESP32 register map](https://github.com/esp-rs/esp-pacs/blob/main/esp32/src/wifi.rs)
identifies the receive filters and queue layout. The observed reset values
apply to this board and SDK revision.

## What changed in the MAC

- [Beacon parsing](../components/cedarmac/join.c) collects advertised legacy rates
  from both rate information elements. Management and EAPOL use a basic
  rate. [Data rate selection](../components/cedarmac/tx_control.c) picks a first rate of up
  to 24 Mbps, subject to the AP's advertised basic rate. Intermediate
  attempts use the fastest advertised rates up to half and a quarter of
  the first rate. The last attempt uses the basic rate. On the test AP
  this gives **24 → 12 → 6 → 1 Mbps**. Each new data frame starts fresh.
  Espressif's full rate controller can also adapt between frames.
- [Transmit DMA](../components/cedarmac/tx_dma.c) reserves slot 0 for station control
  and slot 2 for station data. The [SoftAP](softap.md#simultaneous-station-and-ap)
  uses slot 0 alone and slot 1 alongside a station. In simultaneous
  mode an encrypted AP data frame selects interface 1 in PLCP1 bit 23
  and in the key table. The driver programs the frame lifetime before
  PLCP0, randomizes the contention window and requests an ACK with
  [PLCP0 bit 24](../components/cedarmac/tx_control.c)
  for a unicast 802.11 receiver. For station data that receiver is the AP
  even when the encapsulated Ethernet destination is multicast.
- The two APs share DMA slot 1 and alternate ready queues between
  beacon deadlines. The second AP uses receiver 0 and its automatic
  ACKs, group keys 0/1 and pairwise entry 4. The primary uses receiver 1
  and group keys 2/3. Additional clients draw from opposite ends of
  the [AP key allocation](api.md#sharing-pairwise-keys). With AP RX
  aggregation enabled, the primary can use three Block ACK agreements
  and the second AP can use the station's two.
- [Protected management frames](api.md#protected-management-frames)
  use a different CCMP nonce and authenticated header. On ESP32-PICO-D4
  the ESP-IDF driver used software CCMP and PLCP1 selector 3 in bits
  23–24 for both station and AP departures. CedarMAC uses that selector
  to transmit the completed ciphertext. On receive, policy `0x10103`
  at `0x800` or `0x804` with pairwise key type 3 retains the full
  management MIC for software verification. Data uses hardware CCMP.
- [ESP-NOW](espnow.md) uses transmit slot 3. Its six default unicast key
  entries occupy indices 19–24. When PMF is active, [software](../components/cedarmac_wpa/ccmp.c)
  verifies intact ESP-NOW frames using the radio's non-QoS data CCMP
  format. Ordinary robust actions retain the management format.
  A home-channel change pauses the queue
  until the radio task has updated the keys for the new channel.
  An on-air retry keeps its original sequence and CCMP packet number.
- [The radio task](../components/cedarmac/cedarmac.c) reads the per-queue result word at
  `0x3ff74270 - 60 * slot` before clearing the completion bit, following
  `hal_mac_get_txq_pmd`. Bits 12–15 distinguish success (0), missed ACK (5)
  and errors with a subcode (4). Queue collision and timeout flags are
  separate. An unconfirmed transmission can also mean a lost ACK.
- On the ESP32-PICO-D4, selecting only the AP key index while the
  station had active keys produced `0x40c0` on five consecutive DHCP
  offers. The [published PLCP1 layout](https://github.com/esp-rs/esp-pacs/blob/main/esp32/src/wifi/plcp1.rs)
  labels bits 30–31 as the interface. Setting bit 30 alone produced the
  same error. With bit 23 set, protected AP transmissions reached the
  ACK wait at both 1 Mbit/s and HT20. The [register tests](../tests/apsta_test.c)
  check this selection for all AP key slots and keep clear frames and
  station traffic independent.
- A b/g data frame can retry up to three times at the same or lower advertised
  rates. The driver reuses the DMA buffer and sets the Retry bit,
  preserving the 802.11 sequence number, packet number and protected
  contents. EAPOL, disconnects and unknown hardware errors stop
  pending data retries. See [802.11n retry handling](ht.md#association-and-fallback)
  for HT data and the initial EAPOL-Key exchange.

With `CONFIG_CEDARMAC_BENCHMARK`, a periodic serial line shows the measured
noise floor, check counts, current first-attempt rate and cumulative TX
statistics. TX counts original frames across both queues. Retries count
additional data and initial EAPOL-Key attempts. Unconfirmed counts frames
without a successful completion. Collision and queue timeout counts refer
to individual attempts.
The PHY rate shown is for outbound data. Laptop-to-board throughput measures
the other direction and also depends on the AP and laptop.

## Controlled tests

I varied the transmitter on one connection using a temporary test build.
The table shows medians of three interleaved, five-second TCP streams per
setting. These variants held data rates fixed to isolate individual changes.

| Transmit policy | TCP received (Mbps) | Hardware queue collisions / attempts |
| --- | ---: | ---: |
| Original five slots, 1 Mbps | 1.57 | 466 / 2,380 |
| One data slot, 1 Mbps | 1.81 | 0 / 3,012 |
| One data slot, 24 Mbps | 3.59 | 0 / 5,231 |
| 24 Mbps, check ACKs | 4.08 | 0 / 5,650 |
| 24 Mbps, ACKs and up to two retries at 12 and 6 Mbps | 4.25 | 0 / 7,047 |

The collision flags describe the ESP32's local queues. They do not measure
interference on the air. In a separate variant using random backoff and the
stock maintenance intervals, 40 of 6,080 original frames were unconfirmed
after 1,488 retries. The DMA buffers still matched their pre-transmit bytes
when checked before each retry.

### PHY maintenance

The next experiment used the same initial adaptive policy throughout. Each
round rotated four settings across four-second streams. The starting data
rate was reset for each stream. The PHY could retain state across streams.
The TCP test ran twice in different orders. The UDP test used 1,472-byte
datagrams at an offered 8 Mbps. Values are medians across streams.

| Noise checks | Power check every | TCP run 1 | TCP run 2 | TCP combined (Mbps) | UDP (Mbps) |
| --- | ---: | ---: | ---: | ---: | ---: |
| Off | 4 completions | 3.24 | 4.60 | 3.79 | 7.43 |
| On | 4 completions | 3.51 | 4.06 | 3.94 | 7.56 |
| Off | 5 completions | 3.75 | 4.25 | 4.22 | 7.30 |
| On | 5 completions | 4.00 | 4.00 | 4.00 | 7.33 |

Changing both settings improved TCP in 9 of 16 matched rounds, with
an average difference of +0.08 Mbps. The direction reversed between
sessions. The evidence for a speed gain from PHY timing alone is weak.
The 118,310 TX attempts in these 64 TCP streams raised no local collision
or queue timeout flags. Missed over-the-air ACKs still occurred. The
temporary build also showed first-use queue timeouts during startup,
before the measured transfers. Programming the lifetime before PLCP0
cleared the first-use timeouts in subsequent checks. The station lost its
association once before traffic began and reconnected on the next test.

### Rate selection

In 12 of the 64 TCP streams, more than half the board's attempts used
802.11b rates. Median TCP throughput was 2.58 Mbps in those streams,
versus 4.24 Mbps in the 34 streams with under 10% at those rates. Interference can
both reduce throughput and cause fallback, so this correlation warranted
a separate rate-selection test.

I then compared four starting-rate policies in two more sessions. Each
four-second TCP round used all four policies in a balanced order. All four
allowed three lower-rate retries and used the same PHY maintenance. The
two adaptive policies started at 24 Mbps on this AP.

| First-attempt policy | Median TCP (Mbps) | Range (Mbps) | Unconfirmed / completed TX |
| --- | ---: | ---: | ---: |
| Up after 10 consecutive successes, down after 2 consecutive misses or one exhausted frame | 3.01 | 2.42–5.73 | 76 / 20,110 |
| Adjust using up to 16 recent frames | 3.74 | 1.85–4.92 | 65 / 21,734 |
| Start at 24 Mbps | 3.88 | 3.11–5.27 | 31 / 24,152 |
| Start at 54 Mbps | 3.85 | 3.22–5.25 | 53 / 24,049 |

One frame at the 24 Mbps setting was still in flight at a snapshot and
is excluded from the completed count. All TCP byte counts matched.

Starting at 24 Mbps beat the consecutive-outcome policy in 14 of 16
rounds. The 24 and 54 Mbps policies had similar throughput. The former
needed fewer retries and left fewer frames unconfirmed, so the client
now prefers 24 Mbps when available. A persistently weak link may have to
fall back on every frame. The best first rate can differ on other links.

## Earlier b/g firmware measurements

On 18 December 2026 the same laptop sent iPerf 2.2.1 traffic through the
same channel 13 AP to the ESP32-PICO-D4. Both wireless hops shared
airtime. Each firmware used WPA2-CCMP, a 160 MHz CPU, the same receiver,
and the same lwIP settings. The table shows median application throughput
over three six-second runs. UDP was offered at 8 Mbps. Loss is pooled over
all three runs. The ping column is the median of 24 idle round trips.

| Firmware | TCP Mbps (range) | 1,200 B UDP Mbps / loss | 1,472 B UDP Mbps / loss | Ping ms |
| --- | ---: | ---: | ---: | ---: |
| Station before tuning | 2.31 (2.13–3.00) | 6.08 / 27.9% | 6.69 / 16.0% | 6.13 |
| Station after tuning | 4.26 (3.07–4.69) | 6.68 / 20.2% | 6.76 / 16.2% | 3.92 |
| Espressif b/g awake | 3.64 (3.25–3.81) | 5.64 / 29.2% | 6.87 / 13.4% | 5.61 |
| Espressif default | 2.54 (1.86–3.24) | 3.45 / 49.3% | 6.82 / 15.8% | 116.00 |

The closest comparison is b/g with modem sleep disabled. Firmware runs
were sequential, and interference and AP load changed over time. These
numbers describe one setup. They cannot establish a general speed ranking.
UDP loss remained substantial at the highest offered load.

The tuned b/g image passed flash verification. Three reset checks
each completed WPA2, DHCP and three gateway pings with no local queue
timeouts. Authentication required 1, 8 and 7 requests respectively.
The last serial sample in the 1,200-byte test showed 6,813 original
TX frames, 2,348 retries, 20 unconfirmed frames and no collision or queue
timeout flags. Those are cumulative radio counters, including setup.

In the final connectivity check, the ESP32 answered 87 of 87 pings
as the 180-second receiver window expired. TCP and UDP both refused
traffic on port 5001 afterward.

During flashing, esptool estimated 41.01–41.13 MHz for the configured
40 MHz crystal. [Its estimate comes from UART timing](https://github.com/espressif/esptool/blob/v5.7.0/esptool/loader.py#L1971-L1998).
Across 10 intervals between serial reports, ESP-IDF timestamps
advanced 101.340 s and the laptop's raw monotonic clock advanced
101.344 s. That check would catch a multi-percent error in the
running timer. It cannot measure RF carrier accuracy.

To repeat the end-to-end tests, follow the [benchmark setup](guide.md#benchmark-laptop-to-esp32-throughput)
and run each command with the serial monitor closed.

```sh
python tools/benchmark.py --seconds 6 --repeat 3 --udp-mbps 1 2 4 6 8 --udp-size 1200
python tools/benchmark.py --only udp --seconds 6 --repeat 3 --udp-mbps 1 2 4 6 8 --udp-size 1472
```
