# Wi-Fi modem sleep on the original ESP32

The station powers down the PHY between unsuccessful scans and, after
DHCP, between scheduled beacons. Both paths leave the CPU running, the
Wi-Fi power domain on and ADC2 reserved. On an established link the
station retains its association, keys, DMA buffers and IP address.
CPU light sleep and deep sleep are separate features.

## Select a schedule

Enable `CONFIG_CEDARMAC_MODEM_SLEEP` in menuconfig. It defaults to off.
Set `CONFIG_CEDARMAC_LISTEN_INTERVAL` in AP beacon periods (1–65535,
default 10). The station advertises this value in the association request
and reuses it on reconnect. Some APs reject large intervals.

| Policy | Menuconfig selection | Next scheduled beacon |
| --- | --- | --- |
| Minimum | `CONFIG_CEDARMAC_PS_MIN_MODEM` (default) | Earlier of the next DTIM and the listen interval, within 512 ms |
| Maximum | `CONFIG_CEDARMAC_PS_MAX_MODEM` | Listen interval, within 5 seconds, even if a DTIM occurs sooner |

Both limits round down to whole beacon periods. The maximum mode limit
leaves half the ten-second link timeout for recovery. If a single beacon
period exceeds the limit the radio stays awake. A keepalive or local
traffic can shorten either schedule.

For example, an AP with a 100 TU beacon interval sends a beacon every
102.4 ms. Starting at a DTIM with period 2 and a listen interval of 10,
minimum mode schedules a wake 195.8 ms later and maximum mode schedules
it 1,015 ms later. Both include a 9 ms wake guard. Setting the interval
to 1 wakes the station after 93.4 ms in either mode.

**Maximum mode can miss group traffic.** APs send buffered broadcast and
multicast frames after DTIMs. A station sleeping through a DTIM can miss
ARP requests and discovery traffic. Incoming unicast may wait up to the
next listen interval. Prefer minimum mode when group delivery matters.
See [Espressif's station sleep policies](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-performance-and-power-save.html#station-sleep).

## Application control

After initializing ESP-NETIF and the default event loop, choose one
[startup call](../main/cedarmac.h). `cedarmac_start()` uses menuconfig.
To supply the interval from application code, use the following call.

```c
ESP_ERROR_CHECK(cedarmac_start_with_listen_interval(10));
```

The override returns `ESP_ERR_INVALID_ARG` outside 1–65535. The AP
learns the interval during association, so the interval stays fixed
until the next startup. Task code can change policy on the same link.

```c
ESP_ERROR_CHECK(cedarmac_set_power_save(CEDARMAC_PS_MAX_MODEM));
```

Use `CEDARMAC_PS_MIN_MODEM` to listen at every DTIM or
`CEDARMAC_PS_NONE` for continuous reception. The existing
`cedarmac_set_modem_sleep(false)` selects continuous reception.
`cedarmac_set_modem_sleep(true)` restores the menuconfig policy.

These calls return when the request is posted. A change wakes the radio
task, which handles pending acknowledgements and obtains a fresh beacon
schedule when switching between minimum and maximum. A valid policy
before startup returns `ESP_ERR_INVALID_STATE`. An unknown policy returns
`ESP_ERR_INVALID_ARG`. Without modem sleep compiled in, either sleep
policy returns `ESP_ERR_NOT_SUPPORTED` and continuous reception still works.

## Sleep between scans

`CONFIG_CEDARMAC_DISCONNECTED_SLEEP` defaults to on when modem sleep
is enabled. Disable **Sleep between unsuccessful scans** to keep scanning
continuously while still allowing minimum or maximum sleep after DHCP.

The first [scan](scan.md#channel-selection) starts immediately at boot
and after an established link is lost. If a full pass finds no compatible
AP, the station turns the PHY off for **1, 2, 4, then 8 seconds** between
passes. Subsequent waits stay at 8 seconds. If the AP returns during a
wait, allow for the remaining delay and a scan pass before discovery.
Authentication, key negotiation and DHCP take additional time.

A failed join advances the same schedule. The delay resets when the
station connects, including key negotiation on protected links. The station
honors the later of the scan deadline and any mandatory retry deadline
(2 seconds for rejection, 5 seconds for key failure, up to 60 seconds
for TKIP countermeasures).

The [radio task](../main/cedarmac.c) checks the transmit queues, receive
DMA and interrupts before switching the PHY off. If work interrupts the
wait, the task services it and uses the remaining time. Switching between
minimum and maximum leaves the deadline intact. Continuous reception
cancels the optional delay and resets the retry schedule. Security
deadlines still block probes and new joins.

Each `Scan wait` report gives the selected backoff in milliseconds,
elapsed time and cumulative PHY-off time in microseconds. A zero backoff
means the application cancelled the wait. Security holds can make elapsed
time longer than the selected backoff. These times are separate from the
connected `PS status` counters.

### Check an absent AP and recovery

With the configured test AP unavailable, close the serial monitor and run
the following check. A fixed channel and a unique, unused open network
name work for this test.

```sh
python tests/serial_test.py --expect scan-sleep
```

The test resets the board and checks five waits, including two at the
cap. It requires both elapsed and PHY-off time to match each target
within 50 ms and rejects early discovery or a restart.

For a WPA2 recovery test, start with a separate test AP off. Turn it on
after the second `Scan wait` report from this command.

```sh
python tests/serial_test.py --require-scan-sleep --security wpa2 --expect ping
```

The check requires two complete waits before first discovery, then
WPA2 keys, a DHCP lease and a gateway reply. The default timeout for
both checks is 110 seconds. Use `--timeout` for a slower AP startup.

### Disconnected hardware comparison

The M5StickC (ESP32-PICO-D4, 160 MHz) ran the CedarMAC driver from
`429e0be` and the ESP-IDF v6.1.1 reference with minimum modem sleep.
Both used passive scans on channel 1 with a requested 350 ms dwell.
The reference enabled `CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE` for
[disconnected state sleep](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-performance-and-power-save.html#disconnected-state-sleep)
and its test application supplied the same gaps between blocking scan
calls. CedarMAC scheduled its own retries.

| Requested gap | ESP-IDF PHY off | CedarMAC PHY off |
| ---: | ---: | ---: |
| 1 s | 998.9 ms | 999.3 ms |
| 2 s | 1,999.0 ms | 1,999.3 ms |
| 4 s | 3,999.0 ms | 3,999.3 ms |
| 8 s | 7,999.0 ms | 7,999.3 ms |
| 8 s | 7,999.1 ms | 7,999.3 ms |

These software timings cover one sequence on each build. They count
time from the return of `esp_phy_disable` to the next `esp_phy_enable`
call within each gap. They exclude scanning and do not measure current.
The reference scan calls lasted about 400 ms. CedarMAC spent about
350–360 ms per visit. Selecting continuous reception during another
8-second wait restarted scanning in under 1 ms. Re-enabling minimum
sleep restarted at 1 second. Switching to maximum during the 4-second
wait kept the original deadline. A separate run with maximum sleep
and wildcard probes across channels 1–11 also passed all five waits
with the standard station application.

For recovery, a temporary test build used active scanning, channel
fallback, WPA2-CCMP, HT20 and maximum sleep with a ten-beacon interval.
A receiver filter hid beacons and probe responses for two full passes
at boot. Once connected, it dropped incoming frames until the normal
link timeout, then hid discovery frames for two more passes. The AP
stayed on. The first recovery pass began 2 ms after link loss was
reported. Both searches slept for 1 and 2 seconds, installed fresh
WPA2 keys, obtained DHCP leases and received all three gateway replies.
The station resumed connected sleep after the second lease.

## Packet delivery

1. The [station](../main/join.c) takes its association ID from the
   response and reads the Traffic Indication Map (TIM) from validated
   beacons. An unusable ID or TIM keeps the receiver awake.
2. After DHCP and at least 50 ms without unicast activity, the
   [policy](../main/power_save.c) can request buffering with a Null Data
   frame carrying the Power Management bit. The PHY stays on until the
   AP acknowledges it. Pending transmissions and reorder gaps hold off
   sleep.
3. The [radio task](../main/cedarmac.c) stops the MAC, checks for late DMA
   or queued work and sets an `esp_timer` alarm. It calls ESP-IDF's
   `esp_phy_disable` and `esp_phy_enable` as the Wi-Fi driver. The
   application never needs to call those functions. A local transmission
   or a request for continuous reception wakes the task early.
4. The timer targets 9 ms before the selected beacon. A group indication
   holds the receiver on for at least 15 ms. Group packets extend that
   wait. For buffered unicast the station clears the Power Management
   bit with a second Null Data frame so the AP can release the queue.
5. A missing beacon, uncertain power transition or local traffic returns
   the station to continuous reception. An idle connection periodically
   switches back to active mode for a keepalive. Scanning, authentication
   and the initial key exchange always run awake.

CedarMAC uses the CPU timer for wakeups and protocol timeouts. The
application uses CedarMAC's own control API. The stock Wi-Fi MAC and
`esp_wifi_set_ps` are absent from the firmware.

## Checking a connection

Run the [serial test](../tests/serial_test.py) from Linux with a local
route to the board. Close any serial monitor first. Match the security
mode, sleep policy and listen interval to your firmware.

```sh
python tests/serial_test.py --security wpa2 --expect sleep --sleep-policy max --listen-interval 10
```

The test resets the board and waits for DHCP and two completed naps.
It checks ten random echo payloads sent at least 1.15 seconds apart,
an increase in buffered indications and two later snapshots showing
continued sleep. For longer intervals it increases the spacing to cover
a full nap plus 120 ms. A restart or rejoin during the check fails it.
This works without iPerf or a listener on the board.

Either optional flag also requires a measured nap within half a beacon
period of the target (minimum tolerance 15 ms). Use a quiet network for
this check. Omitting both flags checks connectivity and sleep cycles
without requiring a full-length nap.

The `PS status` counters reset with each association.

| Field | Meaning |
| --- | --- |
| `cycles`, `off` | Completed PHY-off intervals and their total duration against elapsed association time |
| `buffered` | TIMs indicating this station's unicast traffic while the AP was buffering |
| `local` | Wakes with outbound packets queued |
| `missed` | Expected beacons overdue by at least 24 ms while buffering |
| `failed` | Power transitions without confirmation after the applicable MAC retries |
| `DTIM` | Latest valid delivery period in beacons, or zero for an unusable TIM |
| `policy`, `listen` | Requested policy (`off`, `min`, `max`) and advertised interval in beacon periods |
| `longest` | Longest completed PHY-off period in microseconds across policies on this association |

## Hardware comparison

The ESP32-PICO-D4 joined the same WPA2-CCMP AP on channel 11 at HT20
with both drivers. Beacons were 102.4 ms apart and DTIMs were two
beacons apart. The reference used ESP-IDF v6.1.1 with
`WIFI_PS_MAX_MODEM` and the specified listen interval. A separate
reference build timed calls to `esp_phy_disable` and `esp_phy_enable`.
CedarMAC used the driver from `25db89a` at 160 MHz with both aggregation
directions enabled. The laptop sent ten ICMP requests 1.15 seconds apart.

| Driver and policy | Listen interval | Elapsed | Cycles | PHY off | Longest nap | Echo replies |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP-IDF maximum | 1 | 30.00 s | 290 | 25.20 s | 95.8 ms | 10 / 10 |
| CedarMAC maximum | 1 | 30.11 s | 257 | 22.53 s | 93.4 ms | 10 / 10 |
| ESP-IDF maximum | 10 | 30.00 s | 30 | 28.68 s | 996.5 ms | 10 / 10 |
| CedarMAC maximum | 10 | 32.42 s | 30 | 28.93 s | 1,014.2 ms | 10 / 10 |
| CedarMAC minimum | 10 | 30.25 s | 146 | 24.17 s | 195.8 ms | 10 / 10 |

Elapsed time, cycles and PHY-off time use differences between reports
after DHCP. The longest nap is the peak through the last report. The
reference retried its initial connection before DHCP on both runs.
CedarMAC reported one missed beacon deadline in the one-beacon run and
one in minimum mode. All five runs stayed associated during the probes.
The measured nap lengths show the effect of choosing an interval shorter
or longer than the DTIM period. Traffic and reporting boundaries vary
between runs. Measuring current requires external instrumentation.

A separate maximum-mode run requested 50 beacons. At 102.4 ms per
beacon the five-second limit allows 48 periods (4.9152 s). The longest
completed nap was 4.9054 s. All ten echo requests spaced 5.0352 s apart
received replies, with 14 buffered indications and no missed deadlines
or failed transitions through the final report. Five additional laptop
pings 5.5 seconds apart all returned, with round trips ranging from
309 ms to 4,736 ms. This illustrates the latency cost of long intervals.

To check runtime changes, a test application overrode a three-beacon build
setting with seven at startup. It switched from maximum to minimum,
disabled sleep, restored the configured maximum policy, requested
continuous reception and finally selected maximum again. Both periods
of continuous reception held the sleep counters steady. All 54 spaced
echo requests received replies on one DHCP lease. The longest nap was
707.7 ms. The station recovered from one missed beacon deadline and one
unconfirmed power transition.

## Earlier hardware comparison

These measurements were collected before the standalone CedarMAC driver.
The test AP sent a beacon every 102.4 ms and a DTIM every second beacon.
Both runs used the same ESP32-PICO-D4 on WPA2-CCMP and HT20. The reference
used ESP-IDF v6.1.1 with `WIFI_PS_MIN_MODEM` and wrappers around the PHY
calls. Both runs sent ten spaced laptop probes after DHCP.

| Driver | Completed cycles in about 30 s | PHY-off time | Echo replies |
| --- | ---: | ---: | ---: |
| ESP-IDF reference | 146 | 26.22 s | 10 / 10 |
| Earlier station | 142 | 23.55 s | 10 / 10 |

The table uses differences between the first and last periodic reports.
The reports count completed intervals, so the boundaries can include a
partial cycle. Background traffic varied. These are software timings.
Measuring current or battery life requires external instrumentation.

The earlier station also answered all 360 mixed-size requests in a burst test with
both HT aggregation directions active. A separate run after 45 seconds
without laptop probes returned all ten replies, with the slowest taking
638 ms. Its last report showed 396 completed sleeps, six missed beacon
deadlines and three unconfirmed transitions. The connection stayed up.
The WPA2 b/g build passed the sleep check with the benchmark disabled.

A separate HT20 test switched sleep off for 20 seconds and back on
without reconnecting. Two reports ten seconds apart in the disabled
interval both showed 42 sleeps and 6,153 ms off. After re-enabling, the
count increased to 121. All 18 requests across the transitions received
matching replies.
