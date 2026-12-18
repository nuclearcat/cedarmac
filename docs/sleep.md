# Wi-Fi modem sleep on the original ESP32

The station stays associated and powers down the PHY between delivery
beacons. The CPU, MAC state, keys, DMA buffers and lwIP remain available.
This mode leaves the Wi-Fi power domain on and keeps ADC2 reserved.
CPU light sleep and deep sleep are separate features.

Enable `CONFIG_CEDARMAC_MODEM_SLEEP` in menuconfig. It defaults to off.
After [startup](../main/cedarmac.h), task code can request continuous
reception with `cedarmac_set_modem_sleep(false)` and restore automatic
sleep with `cedarmac_set_modem_sleep(true)`. The call returns when the
request is posted. The radio task completes the transition. Calling
before startup returns `ESP_ERR_INVALID_STATE`. Enabling sleep in a build
without the option returns `ESP_ERR_NOT_SUPPORTED`.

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
4. The timer targets 9 ms before the next delivery TIM (DTIM), subject
   to a ten-beacon listen interval and a 512 ms cap. A group indication
   holds the receiver on for at least 15 ms. Group packets extend that
   wait. For buffered unicast the station clears the Power Management
   bit with a second Null Data frame so the AP can release the queue.
5. A missing beacon, uncertain power transition or local traffic returns
   the station to continuous reception. An idle connection periodically
   switches back to active mode for a keepalive. Scanning, authentication
   and the initial key exchange always run awake.

This follows the delivery schedule described in
[Espressif's modem sleep guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-guides/low-power-mode/low-power-mode-wifi.html).
CedarMAC uses the CPU timer for wakeups and protocol timeouts. It does
not link the stock Wi-Fi MAC or use `esp_wifi_set_ps`.

## Checking a connection

Run the [serial test](../tests/serial_test.py) from Linux with a local
route to the board. Close any serial monitor first. Use the matching
security mode for your profile.

```sh
python tests/serial_test.py --security wpa2 --expect sleep
```

The test resets the board and waits for DHCP and two completed naps.
It checks ten random echo payloads sent 1.15 seconds apart, an increase
in buffered indications and two later snapshots showing continued sleep.
A restart or rejoin during the check fails it. This works without iPerf
or a listener on the board.

The `PS status` counters reset with each association.

| Field | Meaning |
| --- | --- |
| `cycles`, `off` | Completed PHY-off intervals and their total duration against elapsed association time |
| `buffered` | TIMs indicating this station's unicast traffic while the AP was buffering |
| `local` | Wakes with outbound packets queued |
| `missed` | Expected beacons overdue by at least 24 ms while buffering |
| `failed` | Power transitions without confirmation after the applicable MAC retries |
| `DTIM`, `policy` | Latest valid delivery period in beacons, or zero for an unusable TIM, and the requested sleep policy |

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
