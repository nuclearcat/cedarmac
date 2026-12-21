# Wi-Fi power saving on the original ESP32

The station powers down the PHY between unsuccessful scans and, after
DHCP, between scheduled beacons. The Wi-Fi power domain stays on and
ADC2 stays reserved. On an established link the station retains its
association, keys, DMA buffers and IP address. The CPU can also enter
[automatic light sleep](#automatic-light-sleep) between beacons.

Modem sleep requires a station-only build. An [active SoftAP](softap.md#simultaneous-station-and-ap)
keeps the PHY awake for its clients, even when the station is disconnected.
ESP-NOW defaults to continuous reception. [Scheduled windows](espnow.md#scheduled-receive-windows)
let an ESP-NOW peer share the station's sleep schedule or sleep between
windows without joining an AP.

The stock [beacon sampling and coexistence power APIs](idf-compatibility.md#conditional-wi-fi-calls)
remain unavailable. In particular, the SDK's `wifi/power_save` example
can build with its resampling path disabled even when requested.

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

## U-APSD

Enable `CONFIG_CEDARMAC_UAPSD=y` with modem sleep, HT and station WMM.
The station can then request buffered unicast without leaving power
save. The setting is off by default. An AP without U-APSD keeps the
legacy wake procedure. An active SoftAP on the station's own radio
prevents modem sleep.

`CONFIG_CEDARMAC_UAPSD_ACS` is the WMM QoS Info mask. Combine voice
(`0x1`), video (`0x2`), background (`0x4`) and best effort (`0x8`).
The default `0xf` waits for a unicast indication in the TIM. With a
subset, the station checks the delivery categories at every scheduled
listen wake. A TIM for a legacy category wakes it fully. This can cost
more airtime than using all four categories.

The station sends a QoS Null trigger with the Power Management bit set
and stays awake until EOSP. Each service period allows two frames.
More Data can request another period. The station returns to active
mode after four consecutive periods with traffic still pending, a
missing trigger acknowledgement, 40 ms without EOSP or a local send.
An empty response to an all-category TIM also wakes it to retrieve
pending management traffic. The effective energy savings depend on the
traffic and the AP. No electrical measurements were made for this mode.

With `WIFI_STATIS_PS`, `uapsd` is the negotiated mask. `triggers` counts
attempted service periods, `service_frames` counts received data frames,
`service_ends` counts EOSP and `service_wakes` counts recovery wakes.
The [SoftAP](softap.md#u-apsd) reports the corresponding release counters.

### Two-board service period check

Use the [paired test application](api.md#two-board-wi-fi-test) on both
boards. Enable modem sleep, station WMM and U-APSD on `--cedar`. Enable
`CONFIG_CEDARMAC_AP_STATS=y` and `CONFIG_CEDARMAC_AP_UAPSD=y` on the
CedarMAC AP on `--reference`. Run `python tests/wifi_pair.py --case uapsd`.
Repeat with only voice and video requested. Rebuild the AP without
U-APSD and use `--case uapsd-legacy` for the final row.

Two M5StickC Plus2 boards running ESP-IDF v6.1.1 used WPA2-CCMP,
maximum modem sleep and an eight-beacon listen interval. The test sent
two bursts of four UDP packets per category and compared AP releases
with station deliveries on the same association.

| Station request | AP | UDP received over three runs | Frames via U-APSD | Triggers / EOSP |
| --- | --- | --- | --- | --- |
| All four (`0xf`) | Enabled | 96/96 | 96 | 48 / 48 |
| Voice and video (`0x3`) | Enabled | 96/96 | 48 | 27 / 27 |
| Voice and video (`0x3`) | Disabled | 96/96 | 0 | 0 / 0 |

In the mixed runs, each station also received one empty EOSP. An earlier
run started during local address announcements. Four of 32 packets
arrived during a full wake. The test now lets startup traffic settle,
requires a confirmed sleeping client, then checks every payload ID and
the service counters. These runs used CedarMAC at both ends.

## Application control

After initializing ESP-NETIF and the default event loop, choose one
[startup call](../components/cedarmac/include/cedarmac.h). `cedarmac_start()` uses menuconfig.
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

The [radio task](../components/cedarmac/cedarmac.c) checks the transmit queues, receive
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

## Dynamic frequency scaling

Enable `CONFIG_PM_ENABLE` and `CONFIG_PM_DFS_INIT_AUTO` under **Component
config → Power Management**. Keep modem sleep enabled to allow the
lowest clock during scan delays and between beacons. ESP-IDF sets the
maximum CPU frequency to the configured default and the minimum to the
crystal frequency. The DFS profile leaves automatic light sleep off. Applications
that configure their own limits with `esp_pm_configure()` can leave
startup DFS off. See [ESP-IDF power management](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/power_management.html).

The [PHY controls](../components/cedarmac/radio_phy.c) acquire an `ESP_PM_APB_FREQ_MAX`
lock before enabling the radio and release it after disabling the PHY.
Continuous reception and SoftAP keep the lock. On a 160 MHz ESP32 with
a 40 MHz crystal, idle CPU cores can drop to 80 MHz with the PHY on and
40 MHz with it off. Other drivers can keep the clock higher. With a
240 MHz maximum, ESP-IDF uses 240 MHz for the APB lock on this chip.

### Verify clock changes

Enable **Print ESP-IDF clock and lock counters with sleep reports**
(`CONFIG_CEDARMAC_DFS_REPORT`) for the test. It enables PM profiling,
which adds overhead. Leave it off for ordinary use. Both the standalone
and ESP-IDF API builds post a copy of the counters to the default event
loop. The radio skips a report if the queue is full. Create the loop
before Wi-Fi initialization to receive reports in an API application.
With profiling enabled, a synchronous report on an M5StickC Plus2 at
115200 baud took 51–53 ms on the radio task.

To try this in a separate build with [a configured WPA2 profile](../README.md#standalone-run)
and ESP-IDF active, run the following from the project root.

```sh
umask 077
cedarmac_dfs_build() {
    idf.py -B build-dfs -D SDKCONFIG="$PWD/sdkconfig.dfs" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.dfs.defaults" "$@"
}
cedarmac_dfs_build menuconfig
cedarmac_dfs_build build
cedarmac_dfs_build -p /dev/ttyUSB0 -b 115200 flash
python tests/serial_test.py --security wpa2 --expect sleep --sleep-policy min --listen-interval 10 --require-dfs
```

The [test defaults](../sdkconfig.dfs.defaults) use minimum sleep and
ten beacons in a fresh configuration. Check the board and channel
options in menuconfig. Use `--sleep-policy max` for a maximum-mode
build. The test performs the [buffered ping check](#checking-a-connection)
and compares complete ESP-IDF profiles after DHCP. It requires new time
in the idle, APB and busy CPU modes, an idle frequency below 80 MHz and
repeated acquisitions of the CedarMAC lock on the same connection.

### DFS on the M5StickC

The ESP32-PICO-D4 ran CedarMAC `1151005` with ESP-IDF v6.1.1, a
160 MHz maximum, 40 MHz crystal, 100 Hz FreeRTOS tick, WPA2-CCMP,
HT20, both aggregation directions enabled and listen interval 10.
Minimum and maximum sleep each passed the clock check, three gateway
pings and ten spaced laptop pings. Minimum mode recovered from two
unconfirmed power transitions. In the maximum-mode test a temporary
receiver filter hid the first two scan passes. The station slept for
1 and 2 seconds before finding the AP. Neither test lost the link
after DHCP.

Another test switched the policy twice on one connection. ESP-IDF
profiler deltas give the time in each mode. The last column uses the
CPU cycle counter and `esp_timer` independently.

| CedarMAC policy and traffic | Time | 40 MHz | 80 MHz | 160 MHz | Mean CPU clock |
| --- | ---: | ---: | ---: | ---: | ---: |
| Continuous reception | 10.01 s | 0% | 97.40% | 2.60% | 81.7 MHz |
| Maximum sleep, ten laptop pings | 14.93 s | 88.05% | 9.64% | 2.31% | 46.1 MHz |
| Maximum sleep, idle | 11.95 s | 88.91% | 9.11% | 1.98% | 45.4 MHz |
| Continuous reception restored | 5.53 s | 0% | 97.35% | 2.65% | 81.4 MHz |

All ten replies arrived. A temporary test hook read the clock after
12,414 frequency switches. All matched the requested rate. No switch
below 80 MHz occurred with the PHY active. The APB clock was 80 MHz
at PHY enable and disable. The table describes a single run and
measures clock time only. Current and battery tests remain pending.

The stock ESP-IDF build returned `WIFI_REASON_AUTH_FAIL` (202) on
this network before key negotiation, including with a 160 MHz CPU
lock during startup. A connected DFS comparison is still pending.

For the disconnected comparison, both drivers used passive scans with
350 ms dwell on channel 1 and minimum sleep. The ESP-IDF test application
inserted gaps of 1, 2, 4, 8 and 8 seconds. CedarMAC scheduled its own
retries. Dividing CPU cycles by elapsed microseconds on the same core
during each PHY-off interval gave **41.0–41.2 MHz** for ESP-IDF and
**41.9–42.1 MHz** for CedarMAC. These averages include short CPU
wakeups. Rechecking the high-resolution deadline after a FreeRTOS
timeout kept each CedarMAC wait to a single PHY-off interval. Both
eight-second waits lasted over 7.999 seconds.

In a separate test the ESP32 ran both ends of a WPA2 exchange in memory.
It renewed group and pairwise keys six times each after measured low-clock
intervals with the PHY off. Protected traffic passed in memory after renewal.
For a key change over the air, see the [two-board AP timing test](softap.md#two-client-test).

## Automatic light sleep

Enable `CONFIG_CEDARMAC_LIGHT_SLEEP` to let ESP-IDF suspend the CPU
while the associated station waits for a beacon. It defaults to off.
The [light sleep profile](../sdkconfig.light-sleep.defaults) enables
modem sleep, power management, startup DFS and FreeRTOS tickless idle.
For an existing configuration, enable `CONFIG_CEDARMAC_MODEM_SLEEP`,
`CONFIG_PM_ENABLE` and `CONFIG_FREERTOS_USE_TICKLESS_IDLE` to expose
the option in menuconfig. Both sleep policies work after DHCP.

The driver keeps an `ESP_PM_NO_LIGHT_SLEEP` lock until the AP has
acknowledged buffering, DMA is idle, the wake timer is armed and the
PHY is off. It takes the lock again before restoring the PHY, including
on an early wake. Failed scans can still use DFS between retries.
Continuous reception, active scans, AP mode and Wi-Fi wake locks keep
the CPU awake.

ESP-IDF selects the next task or timer deadline, including CedarMAC's
one-shot `esp_timer` alarm 9 ms before the target beacon. Both cores
must be idle long enough. A busy task, frequent timer or application
lock can prevent CPU sleep even while the modem sleeps. Hold an
`ESP_PM_NO_LIGHT_SLEEP` lock when a peripheral needs continuous
service, such as a UART receiving commands. See [ESP-IDF power
management](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/power_management.html).

The driver preserves the application's CPU frequency limits at startup.
If it enabled light sleep, it restores the prior setting on radio shutdown
when the active PM configuration still matches. An application that
already enabled light sleep retains that setting.

### Verify CPU sleep

With a [private station profile](../README.md#standalone-run), use a fresh
configuration and add the DFS diagnostics for this test. A new SDK
configuration uses its own board and scan settings. If a saved channel
may have changed, enable [channel fallback](scan.md) in menuconfig.

```sh
umask 077
cedarmac_sleep_build() {
    idf.py -B build-sleep -D SDKCONFIG="$PWD/sdkconfig.sleep" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.light-sleep.defaults;sdkconfig.dfs.defaults" "$@"
}
cedarmac_sleep_build menuconfig
cedarmac_sleep_build build
cedarmac_sleep_build -p /dev/ttyUSB0 -b 115200 flash
python tests/serial_test.py --security wpa2 --expect sleep --sleep-policy min --listen-interval 10 --require-light-sleep
```

Use `--sleep-policy max` for maximum mode. The test requires an increase
in ESP-IDF's `light_sleep_counts` during the [buffered traffic
check](#checking-a-connection). Rejected attempts, time in an idle
clock mode and PHY-off time alone cannot pass. For ordinary operation
omit `sdkconfig.dfs.defaults` in a fresh build to leave profiling off.

### Two-board sleep test

Use the [two-board setup](api.md#two-board-wi-fi-test) with the stock
ESP-IDF AP on USB1. Leave that AP image unchanged. For the station on
USB0, use a fresh build directory and SDK configuration for each driver.
Both use the same [test application](../tests/wifi_pair.c) and temporary
WPA2 profile. The commands below replace the station firmware.

```sh
cedarmac_sleep_reference() {
    idf.py -C tests/espnow_peer -B "$PWD/build-sleep-ref" \
        -D SDKCONFIG="$PWD/sdkconfig.sleep-ref" \
        -D SDKCONFIG_DEFAULTS="$PWD/tests/espnow_peer/sdkconfig.defaults;$PWD/tests/espnow_peer/sdkconfig.roaming.defaults;$PWD/tests/sdkconfig.light-sleep.defaults" \
        -D CEDARMAC_PEER_WIFI_TEST=ON "$@"
}
cedarmac_sleep_pair() {
    idf.py -B build-sleep-pair -D SDKCONFIG="$PWD/sdkconfig.sleep-pair" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.pair.defaults;sdkconfig.light-sleep.defaults;tests/sdkconfig.light-sleep.defaults" \
        -D CEDARMAC_IDF_APP="$PWD/tests/wifi_pair.c" "$@"
}
cedarmac_sleep_reference -p /dev/ttyUSB0 -b 115200 flash
python tests/wifi_pair.py --case light-sleep-idf
cedarmac_sleep_pair -p /dev/ttyUSB0 -b 115200 flash
python tests/wifi_pair.py --case light-sleep
python tests/wifi_pair.py --case wake-light-sleep
```

The `wake-light-sleep` case checks [ESP-NOW windows](espnow.md#scheduled-receive-windows)
on the connected station. It requires new PHY naps and successful
CPU sleeps during each trial. The [two-board results](espnow.md#connected-window-results)
include the event spacing and ping checks.

For `light-sleep`, the station runs autonomously. Polling the UART every
tick would prevent automatic sleep. The host sends commands to the AP
while the station can be asleep. Each trial requires five local and five
downlink ping replies without changing the association, channel or lease.

1. Minimum modem sleep with an application `ESP_PM_NO_LIGHT_SLEEP` lock
   must allow modem naps and prevent CPU sleep.
2. Minimum and maximum modem sleep without that lock must each show
   successful CPU sleeps during idle and downlink. CedarMAC must also
   report new modem naps and buffered unicast indications.
3. Each trial checks that `WIFI_PS_NONE` and a Wi-Fi force-wake lock
   prevent CPU sleep. The last snapshot reports free internal byte-addressable
   heap and the largest available block after returning to continuous reception.

### Automatic sleep results on the M5StickC

The same ESP32-PICO-D4 ran both stations with ESP-IDF v6.1.1, HT20,
WPA2-CCMP, DFS, a 100 Hz tick and an eight-beacon listen interval.
A second M5StickC ran the stock AP on channel 6. Both station builds
included the M5StickC peripheral shutdown code. The table shows one
complete run per driver, with the CedarMAC code from `1d6c38b`.
Both kept one association and DHCP lease.

| Trial | CedarMAC CPU sleeps | ESP-IDF CPU sleeps | Ping replies per driver |
| --- | ---: | ---: | ---: |
| Minimum with application lock | 0 | 0 | 10 / 10 |
| Minimum | 119 | 112 | 10 / 10 |
| Maximum | 27 | 34 | 10 / 10 |

Neither driver slept during continuous reception or a Wi-Fi force-wake
lock. CedarMAC recorded 3, 5 and 3 buffered indications and 14, 4 and 0
missed beacon deadlines respectively. Counts vary with traffic and
reception. Each entry records one successful CPU sleep of any duration.
Current and battery life remain unmeasured.

| Resource in this test app, bytes | CedarMAC | ESP-IDF |
| --- | ---: | ---: |
| Application image | 613,504 | 849,968 |
| Instruction RAM | 59,995 | 88,159 |
| Static data RAM | 89,363 | 38,455 |
| Free internal heap after either automatic trial | 173,852 | 221,792 |
| Largest free block | 110,592 | 110,592 |

The application image was 28% smaller with CedarMAC. The linked feature
sets differ. This build reserved ten receive buffers totaling 39,360
bytes. The [current receive layout](ht.md#receive-path) uses smaller
slots and different wrap storage. The linker maps give static usage.
The heap readings show available memory after traffic. Peak usage can differ.

With the ESP-IDF PM, profiling and tickless idle options held constant,
`CONFIG_CEDARMAC_LIGHT_SLEEP` added 688 bytes to the CedarMAC app
image, 16 bytes of static data RAM and no instruction RAM. This excludes
the runtime allocation for the extra PM lock.

A separate 50-ping test used a temporary AP with a 60-second group-key
renewal interval. CedarMAC installed the replacement key in maximum
mode, switched back to minimum mode and completed all 50 pings on one
lease. A test hook timed PHY restart against 224 scheduled wake targets.
The PHY was ready by each target. Missed beacon deadlines still occurred
with and without CPU sleep. The cause remains open.

A diagnostic station build printed PM counters after passive scan
retries with the test AP off. The PHY powered down for waits of 1, 2,
4, 8, 8 and 8 seconds. The CPU sleep count stayed at zero. After
WPA2 and DHCP the counter advanced. Removing the AP again left the
count unchanged at 67 across waits of 1, 2 and 4 seconds. On reconnect,
the station resumed CPU sleep, answered buffered pings and received
all three gateway replies.

The station example also ran on a separate WPA2 network with HT20,
100 TU beacons, DTIM 2 and a listen interval of ten. Both serial
checks received all ten laptop replies without rejoining. The CPU
column counts new successful sleeps between profiler snapshots during
the check. The remaining counters come from the final station report.

| Policy | CPU sleeps | Longest PHY nap | Buffered indications | Missed deadlines | Unconfirmed PM transitions | Gateway replies |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Minimum | 86 | 195.9 ms | 44 | 13 | 8 | 2 / 3 |
| Maximum | 34 | 1,014.4 ms | 23 | 2 | 9 | 3 / 3 |

## Timer sleep and reconnection

For an application that can drop its connection, compile
[station_sleep.c](../main/station_sleep.c) into the application and
include [station_sleep.h](../main/station_sleep.h). The example uses a
connected station in `WIFI_MODE_STA`. Call it from an application task
that owns the timer wake source and controls reconnection. Suspend any
automatic reconnect handler during the stop.

- `station_light_sleep(1500000)` stops Wi-Fi, sleeps for 1.5 seconds,
  disarms the timer and starts Wi-Fi again. The application resumes
  in place. Wait for station start and call `esp_wifi_connect()` again.
  Even a rejected sleep or early wake attempts a restart. Check the
  return value before continuing.
- `station_deep_sleep(2000000)` stops Wi-Fi and enters deep sleep for
  two seconds. On success the application starts again at boot. The
  example retains only a tagged channel number in RTC memory.
- On boot, initialize Wi-Fi and restore the station profile and country
  policy. For that same profile call `station_wake_channel()` once before
  setting the station configuration. A nonzero result can replace
  `cfg.sta.channel` for this join. Use `WIFI_FAST_SCAN` with channel
  fallback. A cold boot, a different wake source or an out-of-country
  channel gives zero. Keep the original authentication settings. The
  channel hint skips unnecessary dwell time when the AP is still there.

### Reproduce the timer test

Use the [two-board setup](api.md#two-board-wi-fi-test) and the same
stock AP for both runs. Run `python tests/wifi_pair.py --case timer`
with the CedarMAC station. Then flash the reference image on the
station board too and run `python tests/wifi_pair.py --case timer-idf`.
The test transfers the same temporary WPA2 profile over serial after
each reset. It checks the timer wake, AP departure, a new HT20
association, DHCP and five gateway pings after every join. The AP
moves only while the station is asleep.

Two M5StickC Plus2 boards ran ESP-IDF v6.1.1 with the example from
`4a4e5d5`, the paired CedarMAC build with DFS, and the stock peer with
[extra TX buffers](../tests/espnow_peer/sdkconfig.burst.defaults).
Both drivers received all 35 replies on the same station board.
These are single-run times from connect through DHCP in milliseconds.
They exclude sleep, boot and provisioning. No current was measured.

| Join | CedarMAC (ms) | ESP-IDF (ms) | CedarMAC channels visited |
| --- | ---: | ---: | ---: |
| Cold, channel 6 | 1657 | 1952 | 6 |
| Manual light sleep, twice | 1657, 1676 | 1102, 1102 | 6, 6 |
| Deep sleep, still on 6 | 1108 | 1352 | 1 |
| Deep sleep, AP moved from 6 to 1 | 1806 | 1442 | 7 |
| Deep sleep, still on 1 | 1069 | 1322 | 1 |
| Deep sleep, AP moved from 1 to 6 | 1666 | 1952 | 6 |

The paired CedarMAC build counts scan dwells at the station probe
function. Each timer reset visited the saved channel first. The stock
driver's internal scan order was unavailable.

## Packet delivery

1. The [station](../components/cedarmac/join.c) takes its association ID from the
   response and reads the Traffic Indication Map (TIM) from validated
   beacons. An unusable ID or TIM keeps the receiver awake.
2. After DHCP and at least 50 ms without unicast activity, the
   [policy](../components/cedarmac/power_save.c) can request buffering with a Null Data
   frame carrying the Power Management bit. The PHY stays on until the
   AP acknowledges it. Pending transmissions and reorder gaps hold off
   sleep.
3. The [radio task](../components/cedarmac/radio_wait.c) stops the MAC, checks for late DMA
   or queued work and sets an `esp_timer` alarm. It calls ESP-IDF's
   `esp_phy_disable` and `esp_phy_enable` as the Wi-Fi driver. The
   application never needs to call those functions. A local transmission
   or a request for continuous reception wakes the task early.
4. The timer targets 9 ms before the selected beacon. An earlier
   ESP-NOW window can split that nap. The station retains the original
   beacon deadline and the AP keeps buffering. A group indication
   holds the receiver on for at least 15 ms. Group packets extend that
   wait. For legacy buffered unicast the station clears the Power
   Management bit with a second Null Data frame so the AP can release
   the queue. [U-APSD](#u-apsd) can keep the bit set.
5. A missing beacon, uncertain power transition or local traffic returns
   the station to continuous reception. An idle connection periodically
   switches back to active mode for a keepalive. Scanning, authentication
   and the initial key exchange always run awake.

If the AP indicates buffered unicast and the first wake notification
fails, the station schedules one retry after 10 ms. A second failure
restores the one-second retry interval. Another TIM during recovery
does not restart the short retry. The PHY stays awake for at least
one second after a failed transition, including after a successful
early retry. A failed sleep notification still triggers an immediate
request to clear the Power Management bit.

CedarMAC uses `esp_timer` for wakeups and protocol timeouts. The
station example uses CedarMAC's control API. The [ESP-IDF application
build](api.md#radio-and-events) also provides `esp_wifi_set_ps`.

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

## Packet loss after joining

After the scanning and roaming changes, one M5StickC ran the new
station, the earlier CedarMAC revision and then the new station again.
Both builds used ESP-IDF v6.1.1, the same WPA2 profile, HT20 with
aggregation, DFS and maximum modem sleep at listen interval 10.
Signal-based roaming and the optional 802.11k/v/r features were off.

Each [sleep check](../tests/serial_test.py) started with a reboot
and DHCP. The board sent three gateway pings and the laptop sent
ten spaced echo requests. Each [burst test](../tests/ht_echo.py)
used a separate boot and `--count 120 --require-width 20`. The laptop
sent six requests per burst at a nominal 60 requests per second.
The table shows replies per run in the order observed for each test.

| CedarMAC revision | Gateway out of 3 | Spaced out of 10 | Burst out of 120 | Network interface drops during burst runs |
| --- | --- | --- | --- | --- |
| `6ca4075` | 2, 2, 2 | 9, 10, 10 | 109 | 8 |
| `8b5dd42` | 3, 3 | 9, 10 | 120, 100 | 0, 20 |
| `6ca4075` restored | 2, 3 | 10, 10 | 119, 120 | 0, 0 |

Both revisions lost replies. The tests still fail on any missing
laptop reply. The driver counts frames rejected by ESP-NETIF across
the association, including other traffic. A lost reply can also occur
with zero recorded drops. These runs do not establish a cause or a
performance difference between revisions. To isolate the loss, compare
the same traffic with sleep off and trace queue occupancy, allocation
failures and TX confirmations during each burst.

### Paired HT20 burst test

Use the [two-board test application](api.md#two-board-wi-fi-test) with
fresh build directories. Append `sdkconfig.dfs.defaults` to the station
defaults and `tests/espnow_peer/sdkconfig.burst.defaults` to the ESP-IDF
reference defaults, using absolute paths separated by semicolons. Run
`python tests/wifi_pair.py --case ht-burst` with the two serial ports.
The test uses a temporary WPA2 network and four trials per association.
The default is 120 requests per trial. Rebuild the reference image for
`--count 1200` to send 4,800 requests over one association, matching
the long [Linux AP run](#linux-ap-burst-test). Both runners accept
multiples of six from 12 to 1,200. Very short trials may end before
the first modem nap or aggregate.

Channel 6 is the default. Rebuild both images to run
the same comparison on `--channel 1` or `--channel 11`. Both endpoints
start on the selected channel and the station verifies it at association
and after each trial. Use `--listen-interval 10` (the
default) or `--listen-interval 8` to compare how much traffic the AP
must buffer. The station checks the configured interval before starting
Wi-Fi. This setting also applies to the BLE and Classic burst tests. Sleep is
off, maximum, maximum and off in that order. Each trial requires every
unique reply, evidence of aggregation in both directions and the
expected sleep behavior.

For a control with stock ESP-IDF on both boards, use `--case ht-burst-idf`
with the station connected to the `--cedar` port. Rebuild the stock
station to check the selected power policy and channel after each trial.
The AP measures the same number of replies. The stock station lacks CedarMAC's
aggregation and sleep counters.

On two M5StickC Plus2 boards running ESP-IDF v6.1.1, three consecutive
runs of this test on the driver based on `3b21a13` returned 720/720
with sleep off and 720/720 with maximum sleep. The station reported
no ESP-NETIF drops, reorder skips, allocation failures or TX queue
drops. Its transmit queue sometimes filled while it drained buffered
requests and the network task waited for space.

The reference AP processes replies on the lwIP thread to avoid a
six-message receive mailbox. Even with 128 dynamic TX buffers the AP
sometimes refused a submission after 64 queued requests. The test counts
those waits and retries only refused submissions within their original
100 ms burst. Accepted requests are never sent again.

Rebuild the reference image to see the peak number of submitted
requests still awaiting a reply and the missing sequence numbers
(zero-based within each trial). The count includes packets in flight and replies on the
return path. It cannot measure the AP's internal queue depth. Compare
the missing sequences with the station's delivered, skipped and failed
TX counters. The AP, buffering and traffic source differ from the
laptop runs above. Their original loss remains unexplained.

Both burst runners print the active TX Block ACK mask before and
after each CedarMAC trial. Bit 0 indicates an agreement on TID 0.
`TX Block ACK missing on TID 0` means the station closed it after
[eight consecutive aggregate attempts without a confirmed member](ht.md#transmit-a-mpdus).
The test still requires a TX Block ACK in each trial, even if every
echo arrives as an individual frame.

### Linux AP burst test

Use the same station image as for the paired test, including DFS.
On Linux use Python with pyserial and dbus-python, NetworkManager
permission to start an AP on a disconnected adapter and permission
to use datagram ICMP sockets. Leave 192.168.5.0/24 free. For example,

```sh
python3 tests/linux_burst.py --cedar /dev/ttyACM0 --wifi-device wlan0 --count 1200
```

To isolate the ESP32 AP's buffering behavior, repeat the
[Classic Bluetooth test](integration.md#linux-classic-client) on this AP
with an ESP32 station and a separate Linux Bluetooth client. Leave the
Wi-Fi interface on the local host and use SSH for the Bluetooth peer.
Run with and without `--classic-ssh` at the same `--listen-interval`
(8 or 10 beacons, default 10).

```sh
python3 tests/linux_burst.py --cedar /dev/ttyACM0 --wifi-device wlan0 \
    --count 120 --listen-interval 10 --classic-ssh user@host
```

For a control, flash the stock [Classic reference image](integration.md#classic-bluetooth)
on the same board. Keep the Linux AP, Bluetooth client and traffic unchanged.

```sh
python3 tests/linux_burst.py --idf /dev/ttyACM0 --wifi-device wlan0 \
    --count 120 --listen-interval 10 --classic-ssh user@host
```

The client opens its L2CAP link after the station joins. Each trial
requires at least five echoes on that link. After Wi-Fi shutdown,
the test checks L2CAP progress every second for four more seconds.

The temporary WPA2 AP and station use static addresses .1 and .2,
without DHCP or a new default route. The test sends six laptop echo
requests every 100 ms. As with the paired test, use `--channel` to
select 1, 6 (default) or 11. It keeps one association across
four trials and requires every reply. Both drivers check the selected
policy and channel. CedarMAC also checks for aggregation in both
directions, queue and interface drops, and the expected naps and
buffered delivery. Only CedarMAC supports `--history`. The peak wait
covers the whole start. Other numbers are
changes during one trial. The test takes a final snapshot even after
missing replies. It never retransmits requests.

On an M5StickC Plus2 with ESP-IDF v6.1.1 and a diagnostic build based
on `e8cc821`, sleep off returned 2,400/2,400 replies and maximum sleep
returned 2,390/2,400. All requests reached the station. Seven submissions
to the full 16-entry TX queue expired after 40.8–47.3 ms (five scheduler
ticks). None overlapped a periodic power report. The remaining losses
occurred alongside unconfirmed transmissions. Missing confirmations
alone cannot prove that the AP missed the frame.

With a 200 ms test budget, the longest enqueue took 74.3 ms and no
submission expired, though one reply still went missing. The driver
uses 150 ms to accommodate these waits without increasing the queue
depth. This isolates one cause of lost replies. The earlier network
interface drops on the external AP remain unexplained.

### Existing WPA2 AP burst test

The [OpenWrt comparison](openwrt.md) records delivery, latency, station
counters and AP retries at several listen intervals on the same board.

Use one original ESP32 and a **trusted direct USB cable**. Connect the
Linux sender by Ethernet to the same private LAN. The AP must provide
access to DHCP and a gateway that answers ping. Use a visible WPA2-PSK
network with WMM, HT20 and CCMP on channel 1, 6 or 11. The sender needs
the Python dependencies and ICMP permission from the [Linux AP
test](#linux-ap-burst-test). The test leaves the AP configuration alone.

From the repository root in an ESP-IDF shell, build the
[Classic station and stock control](integration.md#classic-bluetooth)
in fresh build directories. The [CedarMAC defaults](../tests/sdkconfig.external.defaults)
disable directed probes and enable the station recorder. The
[stock defaults](../tests/espnow_peer/sdkconfig.external.defaults)
match dynamic frequency scaling and the
[16-packet lwIP ARP queue](api.md#ipv4-startup-traffic).

```sh
export IDF_TARGET=esp32
tests_dir="$PWD/tests"
peer="$tests_dir/espnow_peer"
cedar_cfg="$PWD/sdkconfig.defaults;$PWD/sdkconfig.api.defaults;$PWD/sdkconfig.pair.defaults"
cedar_cfg="$cedar_cfg;$PWD/sdkconfig.dfs.defaults;$tests_dir/sdkconfig.classic.defaults"
cedar_cfg="$cedar_cfg;$tests_dir/sdkconfig.coex.defaults;$tests_dir/sdkconfig.external.defaults"
idf.py -B build-external -D SDKCONFIG="$PWD/build-external/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$cedar_cfg" -D CEDARMAC_IDF_APP="$tests_dir/wifi_pair.c" \
    -D CEDARMAC_PAIR_CLASSIC=ON -D CEDARMAC_PAIR_EXTERNAL=ON build

stock_cfg="$peer/sdkconfig.defaults;$tests_dir/sdkconfig.classic.defaults"
stock_cfg="$stock_cfg;$peer/sdkconfig.classic.defaults;$peer/sdkconfig.burst.defaults"
idf.py -C "$peer" -B "$PWD/build-external-stock" -D SDKCONFIG="$PWD/build-external-stock/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$stock_cfg;$peer/sdkconfig.external.defaults" \
    -D CEDARMAC_PEER_WIFI_TEST=ON -D CEDARMAC_PAIR_CLASSIC=ON -D CEDARMAC_PAIR_EXTERNAL=ON build
```

Flash one image at a time on the same test board. Each flash replaces
the bootloader, partition table and application. Omit `--classic-ssh`
to leave the Bluetooth controller uninitialized.

```sh
(cd build-external && esptool --chip esp32 --port /dev/ttyUSB0 write-flash @flash_args)
python3 tests/linux_burst.py --cedar /dev/ttyUSB0 --external-ap --history \
    --channel 1 --listen-interval 8 --count 1200 --classic-ssh user@host
(cd build-external-stock && esptool --chip esp32 --port /dev/ttyUSB0 write-flash @flash_args)
python3 tests/linux_burst.py --idf /dev/ttyUSB0 --external-ap \
    --channel 1 --listen-interval 8 --count 1200 --classic-ssh user@host
```

Enter the SSID, AP MAC (BSSID) and WPA2 passphrase or 64-digit hex key
at the hidden prompts. The runner checks the image and driver before
sending the profile. USB framing uses hex without encryption. Disable
serial recording and use only a board and network you control. The test
image keeps Wi-Fi settings in RAM and accepts only station test commands.
The regular pair image still accepts only generated profiles.

The existing AP fixture accepts `--listen-interval` values from 1 to 10
beacons. For a latency comparison, use 1 to listen at each beacon or
3 for the ESP-IDF station default. The temporary AP fixture uses 8 or 10.
The sender reports the median, 95th percentile (nearest rank) and
maximum round-trip time of verified replies. It matches sequence
numbers even when the order changes. Missing replies count as loss
and have no latency sample. For burst traffic the sender also groups
all missing replies by position within a burst. Position 0 is the
first request, regardless of which payload size it used.

Use `--timings run.csv` on either AP fixture to record every request.
Choose a new filename for each boot. Rows include the trial number,
sleep policy, zero-based sequence and burst position, payload size
and send and receive times in microseconds relative to the first
send in that trial. A missing reply leaves `received_us` blank.
The sender writes the rows after each trial, including trials with
loss. The file contains no addresses, credentials or packet contents.

The test checks the pinned BSSID, channel, HT20 negotiation, WPA2 and
one DHCP lease. It uses a directly connected private IPv4 address for
the bursts and checks five gateway replies before and after the four
trials. Each Classic run also checks numbered L2CAP echoes through Wi-Fi
shutdown. The runner resets the station on exit, including after a failure.
Any lost reply fails the comparison. If only some gateway pings return
on the original association, the runner reports the loss and continues
collecting burst results. A disconnect or no gateway response stops the test.

On either AP fixture, choose `--burst-size` 3, 4, 6 (default) or 12.
At 60 requests per second these give gaps of 50, 66.7, 100 and 200 ms
respectively. Choose a request count from 12 to 1,200 that gives a
whole number of bursts. Use `--count 1200` for a 20-second send window
at each setting. All burst tests require evidence of aggregation in
both directions on CedarMAC.

The 50 ms gap matches CedarMAC's [idle period](../components/cedarmac/power_save.c)
after activity. A stream at that interval can keep the PHY awake
through most of a maximum-sleep trial. Compare `naps` and `off_us`
alongside latency and delivery.

For a low-rate control, use `--spaced` in place of `--count` and
`--burst-size`. Each trial sends ten single requests 1.15 seconds apart,
longer than a ten-beacon nap at 100 TU. CedarMAC checks for naps and
buffered unicast indications at maximum sleep without requiring aggregation.

#### Check recovery after a failed wake

With the external AP test firmware on the ESP32, add `--wake-check` to
withhold one wake notification during each maximum-sleep trial. Use
eight beacons so a normal nap leaves room in the AP's queue.

```sh
python3 tests/linux_burst.py --cedar /dev/ttyUSB0 --external-ap --history \
    --channel 1 --listen-interval 8 --count 360 --wake-check
```

When the AP indicates waiting unicast, the [test application](../tests/wifi_pair.c)
reports one local submission failure to the power-save policy before
the station transmits its wake frame. It measures the time to the next
wake request. The check requires a delay of at least 10 ms and less
than 100 ms, one burst interval at the default size. It also checks
the [retry counters](api.md#diagnostics) when available. The usual
delivery and sleep checks still apply. The test leaves both sleep-off
trials unchanged. Without `--wake-check` the test never withholds a
notification. In the [OpenWrt comparison](openwrt.md#recovery-after-a-failed-wake)
the M5StickC Plus2 requested a retry in under 19 ms in all ten trials
with an injected failure.

### Retest with WMM and DFS

On `e29e60c` the same M5StickC Plus2 ran both fixtures with ESP-IDF
v6.1.1, default task affinities, WMM, DFS and an eight-entry receive
window. The ESP-IDF AP rows combine three boots. The Linux AP rows
use one association on an ath12k adapter. Each trial used six requests
per 100 ms. The counters cover all station traffic during the trials.

| AP | Sleep | Echo replies | TX queue waits | TX retries |
| --- | --- | ---: | ---: | ---: |
| ESP-IDF | Off | 720/720 | 0 | 94 |
| ESP-IDF | Maximum | 720/720 | 198 | 55 |
| Linux | Off | 2,400/2,400 | 0 | 928 |
| Linux | Maximum | 2,400/2,400 | 793 | 599 |

The peak enqueue wait was 10.9 ms with the ESP-IDF AP and 31.7 ms with
Linux. No queue waits timed out. Both fixtures recorded zero final TX
failures, allocation failures, queue drops, skipped receive positions
and ESP-NETIF drops. The original external AP still needs a comparison
with the same traffic and both sleep settings. Both test runners now
separate skips caused by a Block Ack Request from reorder timeouts
when the station firmware supplies those counters.

### Classic Bluetooth burst comparison

For each row, the same M5StickC Plus2 station joined a Linux ath12k
AP on channel 6. A second Linux computer ran one Classic L2CAP link
throughout. Run the [Linux AP test](#linux-ap-burst-test) with
`--count 1200` and `--classic-ssh`. Each association carries two trials
per power policy. The peak counts unanswered requests observed by the
sender. It includes replies in flight. The L2CAP count covers both
policies and the shutdown check.

| Station | Beacons | Sleep off | Maximum sleep | Peak off / max | L2CAP echoes |
| --- | ---: | ---: | ---: | ---: | ---: |
| Stock ESP-IDF v6.1.1 | 10 | 2,400/2,400 | 2,400/2,400 | 6 / 6 | 725 |
| Stock ESP-IDF v6.1.1 | 8 | 2,400/2,400 | 2,400/2,400 | 6 / 12 | 738 |
| CedarMAC station-only | 10 | 2,398/2,400 | 2,400/2,400 | 55 / 66 | 698 |
| CedarMAC station-only | 8 | 2,399/2,400 | 2,399/2,400 | 26 / 57 | 708 |
| Full CedarMAC before `d8d06fe` | 10 | 2,397/2,400 | 2,397/2,400 | 27 / 71 | 709 |
| Full CedarMAC before `d8d06fe` | 8 | 2,399/2,400 | 2,400/2,400 | 16 / 54 | 708 |
| Full CedarMAC at `d8d06fe` | 10 | 2,400/2,400 | 2,400/2,400 | 30 / 66 | 710 |
| Full CedarMAC at `d8d06fe` | 8 | 2,344/2,400 | 2,400/2,400 | 129 / 57 | 651 |

The CedarMAC images used the [Classic scheduler](integration.md#optional-classic-scheduler)
and the station recorder. The full build at `d8d06fe` had 798 queue
waits at ten beacons with maximum sleep. None timed out. At eight
beacons the first sleep-off trial missed two replies. The station
recorded no new TX Block ACKs in the next three trials. Both
maximum-sleep trials delivered all replies and failed the separate
aggregation check. The last sleep-off trial missed 54 replies, with
41 receive allocation failures and five TX queue timeouts.

These results show why counting replies alone can miss a change in
the transmit path. They do not isolate the effect of the listen
interval. The results on the [ESP-IDF AP](integration.md#classic-interoperability-results)
also differ. The earlier losses on the external AP still need a
comparison on that network.

#### Matched channel tests

One M5StickC Plus2 station ran full CedarMAC at `d8d06fe` or stock
ESP-IDF v6.1.1. The AP was a second Plus2 running stock Wi-Fi or a
Linux ath12k adapter. A separate Linux laptop handled one Classic
L2CAP link. The CedarMAC image included ten RX buffers, the optional
scheduler and the 32-entry recorder. Wi-Fi-only runs used the same
image with Bluetooth left uninitialized.

Use the [paired](#paired-ht20-burst-test) and [Linux](#linux-ap-burst-test)
fixtures at `e7d17db` with `--listen-interval 8 --count 1200` and
`--channel 1`, `6` or `11`. Each station configuration used one
association per channel and AP. The Wi-Fi-only and stock columns
count replies out of 4,800. The sleep columns count CedarMAC replies
with Classic out of 2,400 per policy. Peak unanswered requests are
for CedarMAC with Classic. The laptop counted verified Bluetooth
echoes over both policies and the shutdown check.

| AP | Channel | CedarMAC Wi-Fi only | Classic, sleep off | Classic, max | Peak off / max | Stock + Classic | L2CAP CedarMAC / stock |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| ESP32 | 1 | 4,800 | 2,400 | 2,394 | 6 / 60 | 4,800 | 802 / 762 |
| ESP32 | 6 | 4,800 | 2,400 | 2,400 | 6 / 54 | 4,800 | 767 / 765 |
| ESP32 | 11 | 4,800 | 2,400 | 2,400 | 6 / 54 | 4,800 | 795 / 763 |
| Linux | 1 | 4,800 | 2,366 | 2,384 | 96 / 163 | 4,795 | 739 / 731 |
| Linux | 6 | 4,800 | 2,298 | 2,400 | 170 / 54 | 4,800 | 676 / 734 |
| Linux | 11 | 4,800 | 2,399 | 2,400 | 29 / 54 | 4,800 | 716 / 733 |

On the ESP32 AP, CedarMAC missed requests 720–725 in one maximum-sleep
trial on channel 1. The AP accepted all submissions without waiting.
The station skipped six receive positions as its reorder window
advanced. It recorded no Block Ack Request or timeout skips, allocation
failures, interface drops or TX queue timeouts. A separate repeat on
channel 1 returned all 4,800 replies with 798 verified L2CAP echoes
and no skipped receive positions.

On Linux, 137 of the 153 missing CedarMAC replies occurred with sleep
off. All five missing stock replies also occurred with sleep off. On
channel 6 alone, CedarMAC counted 81 receive allocation failures, 13
TX queue timeouts and six failed transmissions. The first frozen sample
recorded 49 deliveries and 11 allocation failures in 102 ms with the
16-entry TX queue full. The sender submitted six requests per 100 ms.
These counters include other traffic and cannot identify the fate of
each request.

With Bluetooth off, CedarMAC returned all 14,400 replies on each AP.
With Classic, it returned 14,394 on the ESP32 AP and 14,247 on Linux.
The laptop verified echoes during all four trials of every Classic
run. CedarMAC began and ended each trial with an active TX Block ACK
agreement and recorded Block ACKs during every trial. The APs, traffic
sources and buffering differed, so these results cannot isolate the
cause of the loss.

### Core affinity

With the longer station HT retry chain in `6fc9d9e`, repeat the Linux
test with fresh build directories. For the split build append these
two settings to the same defaults on a dual-core ESP32.

```ini
CONFIG_ESP_MAIN_TASK_AFFINITY_CPU1=y
CONFIG_LWIP_TCPIP_TASK_AFFINITY_CPU1=y
```

The radio remained on CPU 0 at priority 22. In the default build
`app_main` ran on CPU 0 and lwIP could run on either CPU. These are
the four consecutive 4,800-request runs on the same M5StickC Plus2.
Each row used one association, HT20, DFS, listen interval 10 and the
default eight-entry receive window.

| Tasks | Sleep off | Maximum sleep | Longest queue wait | RX positions skipped |
| --- | ---: | ---: | ---: | ---: |
| Default | 2,397 / 2,400 | 2,399 / 2,400 | 45.9 ms | 4 |
| Both on CPU 1 | 2,400 / 2,400 | 2,400 / 2,400 | 29.3 ms | 0 |
| Both on CPU 1 | 2,400 / 2,400 | 2,400 / 2,400 | 26.6 ms | 0 |
| Default | 2,400 / 2,400 | 2,400 / 2,400 | 25.3 ms | 0 |

No run recorded a queue drop, allocation failure or ESP-NETIF drop.
The first split run had one unconfirmed transmission despite receiving
every reply. Both layouts had a clean run and the first run's missing
replies coincided with skips even with sleep off. These measurements
do not establish a CPU scheduling cause. The default affinities are
unchanged. See [reader placement](integration.md#where-to-run-the-receiver)
for a separate socket throughput test.

Two subsequent Linux AP runs with the default CPU placement and
[WMM queues](ht.md#station-priorities) returned all 4,800 replies each.
With the driver from `97c5407` the longest queue wait was 22,981 µs.
With [paired A-MSDU TX](ht.md#transmit-a-msdus) also enabled on
`ad84c9d` it was 22,917 µs. Both runs used TX and RX Block ACK
and recorded zero skipped receive positions, queue drops and ESP-NETIF
drops. This checks the combination of settings. TID 0 traffic under
an active Block ACK agreement still uses A-MPDU.

### Earlier automatic light sleep comparison

For a separate check of [automatic light sleep](#automatic-light-sleep),
the M5StickC ran two unprofiled builds of `ec42fb1`. Both used HT20,
aggregation, DFS, tickless idle, maximum modem sleep at ten beacons and
the socket benchmark receiver. The only configuration difference was
`CONFIG_CEDARMAC_LIGHT_SLEEP`.

| CPU sleep | Spaced replies after each boot | Follow-up on a live connection |
| --- | ---: | ---: |
| Enabled | 8 / 10, 9 / 10 | 29 / 30 |
| Disabled | 10 / 10, 10 / 10 | 30 / 30 |
| Enabled again | 10 / 10 | 30 / 30 |

The follow-ups used the same payload sizes and 1.15 s spacing, with up
to 1.1 s extra for outstanding replies and no retries. These sequential
tests on a shared channel cannot isolate the cause of the missed replies.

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
