# HT20 and Classic Bluetooth on OpenWrt

In the first 16 completed runs CedarMAC returned 28,786/28,880 Wi-Fi
replies. Stock ESP-IDF returned 28,872/28,880. Every Classic L2CAP
link continued through Wi-Fi shutdown. The [trial data](openwrt-ht20.csv)
include missed replies and failed checks.

Several losses during maximum sleep fit the AP's
[power-save queue limit](#buffering-during-maximum-sleep). With
Classic active, Wi-Fi also lost replies while the modem stayed awake.

## Test setup

One M5StickC Plus2 ran CedarMAC and the stock ESP-IDF v6.1.1 Wi-Fi
driver in turn. The AP was a Zbtlink ZBT-WE826 (16M) running OpenWrt
24.10.5 with the rt2800_wmac driver, channel 1, HT20, 100 TU beacons,
WMM and WPA2-CCMP. The sender used Ethernet on the same LAN. The AP
kept its existing configuration and shared the channel with other traffic.
A separate Linux laptop running BlueZ 5.85 initiated the
[Classic L2CAP link](integration.md#linux-classic-client).

The firmware was built at `6ee445b`. Follow the
[existing AP instructions](sleep.md#existing-wpa2-ap-burst-test) with
`--channel 1`. Both images used dynamic frequency scaling, a 160 MHz
maximum, a 100 Hz FreeRTOS tick and a 16-packet
[ARP queue](api.md#ipv4-startup-traffic). CedarMAC used WMM, an
eight-entry receive window, the 32-entry recorder and the
[optional scheduler](integration.md#optional-classic-scheduler).
Stock used its six-entry receive window. Wi-Fi-only tests left the
Bluetooth controller uninitialized in the same binaries.

Each run used a new boot and one DHCP lease. The four trials ran
with sleep off, maximum, maximum and off, in that order. Both
drivers checked the policy and channel. CedarMAC also counted naps
and buffered unicast indications. Stock only reports the requested policy.
No external power measurements were taken.

One Wi-Fi-only CedarMAC boot with eight beacons timed out during
the four-way handshake (reason 15), before DHCP or any traffic
trial. A new boot with the same settings joined. The failed join
is separate from the measurements below.

## Matched runs

With `--count 1200`, the host sent six requests per 100 ms. Each sleep
column counts replies out of 2,400 across two trials. The 95th percentile
in milliseconds pools verified replies within that policy. Gateway
counts cover five station pings before and five after the trials. L2CAP
counts include the check after Wi-Fi shutdown. Every lost reply fails
the test even when the other checks pass.

| Station | Beacons | Classic | Off | p95 ms | Maximum | p95 ms | Gateway / 10 | L2CAP |
| --- | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CedarMAC | 8 | Off | 2,398 | 16.8 | 2,392 | 770.0 | 9 | — |
| ESP-IDF | 8 | Off | 2,399 | 10.6 | 2,399 | 727.3 | 9 | — |
| CedarMAC | 10 | Off | 2,400 | 20.2 | 2,388 | 960.8 | 10 | — |
| ESP-IDF | 10 | Off | 2,400 | 9.6 | 2,396 | 919.1 | 10 | — |
| CedarMAC | 1 | On | 2,396 | 28.6 | 2,391 | 83.7 | 10 | 741 |
| ESP-IDF | 1 | On | 2,400 | 59.5 | 2,400 | 58.9 | 10 | 777 |
| CedarMAC | 3 | On | 2,394 | 28.9 | 2,398 | 260.7 | 10 | 752 |
| ESP-IDF | 3 | On | 2,400 | 59.7 | 2,400 | 59.7 | 10 | 780 |
| CedarMAC | 8 | On | 2,393 | 31.4 | 2,382 | 755.1 | 10 | 790 |
| ESP-IDF | 8 | On | 2,398 | 63.7 | 2,400 | 63.6 | 10 | 772 |
| CedarMAC | 10 | On | 2,388 | 52.7 | 2,388 | 964.9 | 10 | 780 |
| ESP-IDF | 10 | On | 2,400 | 61.9 | 2,400 | 61.8 | 10 | 767 |

At eight and ten beacons, CedarMAC returned 19,129/19,200 Wi-Fi
replies versus 19,192/19,200 for stock. With Classic active, the
totals were 9,551/9,600 and 9,598/9,600 respectively. Linux verified
1,570 CedarMAC and 1,539 stock L2CAP echoes across those four runs.

CedarMAC recorded 2,461 waits for TX queue space in these eight- and
ten-beacon runs, all during maximum sleep. The longest wait was
24.1 ms. None expired. There were no TX queue drops, receive allocation
failures or ESP-NETIF drops. The [earlier interface drops](sleep.md#packet-loss-after-joining)
remain unexplained. We could not establish whether this was the same AP.

With Classic active and sleep off, the first request of a burst
accounted for 17 of 19 missing replies on CedarMAC. OpenWrt reported
23 failed transmissions and the station skipped 16 receive positions. With
Classic and maximum sleep at eight beacons, 18 replies went missing.
CedarMAC skipped 18 positions and OpenWrt recorded 19 failed
transmissions. Two entire six-request bursts were missing. A full
power-save queue cannot explain losses with sleep off.

### Shorter listen intervals with Classic

Changing the interval from ten beacons to three reduced CedarMAC's
maximum-sleep p95 from 964.9 to 260.7 ms. Listening at every beacon
reduced it to 83.7 ms. Three beacons gave the most replies of these
four maximum-sleep settings, with two losses. Each setting had one boot
in this series. The comparison does not establish a general optimum.

Stock returned all 9,600 Wi-Fi replies at one and three beacons.
With Classic active its maximum-sleep p95 stayed between 58.9 and
63.6 ms across all four intervals. Stock exposes no matching counters
for naps and PHY-off time in this test. The latency measurements
cannot tell us how much power either driver saved.

### Spaced requests

With `--spaced`, each trial sent ten individual echo requests 1.15 s
apart. Each policy column counts replies out of 20. These tests
require evidence of naps and buffered unicast indications on CedarMAC. They
have no aggregation requirement.

| Station | Beacons | Classic | Off | p95 ms | Maximum | p95 ms | Gateway / 10 | L2CAP |
| --- | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CedarMAC | 10 | Off | 20 | 10.2 | 20 | 1021.9 | 10 | — |
| ESP-IDF | 10 | Off | 20 | 6.1 | 20 | 957.7 | 10 | — |
| CedarMAC | 10 | On | 18 | 106.2 | 20 | 1007.6 | 10 | 520 |
| ESP-IDF | 10 | On | 20 | 57.8 | 20 | 111.4 | 9 | 510 |

Both missing CedarMAC replies came from trials with Classic active
and Wi-Fi sleep off. Each trial had one AP transmission failure and
one skipped receive position. At maximum sleep the same link returned
20/20 Wi-Fi replies and CedarMAC recorded 20 buffered unicast indications.
The stock Classic run failed its first gateway check before the
Bluetooth link started. The wired sender received all 40 replies.

A preliminary stock Classic run with the SDK's three-packet ARP
queue returned 35/40 spaced replies and 5/10 gateway replies. The
matched run used a 16-packet queue. These separate observations do
not show why the spaced requests went missing. The [six cold starts](api.md#ipv4-startup-traffic)
tested the effect of ARP queuing on the first burst separately.

## Buffering during maximum sleep

The [OpenWrt package](https://github.com/openwrt/openwrt/blob/v24.10.5/package/kernel/mac80211/Makefile#L12)
uses mac80211 from Linux 6.12.61. Its power-save buffer holds
[64 frames](https://github.com/gregkh/linux/blob/v6.12.61/net/mac80211/sta_info.h#L759)
per station and access category. When full, it
[discards the oldest frame](https://github.com/gregkh/linux/blob/v6.12.61/net/mac80211/tx.c#L473-L480).
At 100 TU per beacon, ten beacons take 1,024 ms. Eleven bursts can
arrive in that time, or 66 packets. Eight beacons take 819.2 ms and
can cover nine bursts, or 54 packets. Other unicast traffic, missed
wakeups and the timing of each burst affect the actual queue.

In a separate diagnostic run with stock Wi-Fi, Bluetooth off and a
ten-beacon interval, the wired host sent requests 870–935 over
1,001 ms. Replies 872–935 arrived 1,042–1,062 ms after the first
request. The two oldest replies were missing. OpenWrt recorded zero
failed transmissions to that station during the trial. The pattern
fits the queue limit. We did not observe the discard operation itself.

The AP also exposed the station's `num_ps_buf_frames` in mac80211
debugfs. A separate CedarMAC trial with Classic at ten beacons reached
64 buffered frames. At eight beacons with Classic, the observed peak
at maximum sleep was 49 for CedarMAC and six for stock. These are
sampled lower bounds. Frequent queue reads add CPU load on this
router, so the matched runs above read only the station and channel
counters before and after each trial.

In the first series at ten beacons, the Wi-Fi-only CedarMAC run
lost 12 replies at maximum sleep. All 12 occurred in pairs at the
start of a burst. In each case the next 64 replies arrived together.
For instance, the host sent requests 138–203 in 1,001 ms. Replies
140–203 arrived 1,014–1,052 ms after request 138. The AP recorded
1,195 transmissions and zero failures during the 1,200-request trial.
With Classic active, 10 of the 12 missing replies at maximum sleep
followed the same pattern.

Eight beacons provided less time for a queue to fill, but a longer
delivery delay still occurred. In the Wi-Fi-only CedarMAC run the
last 72 requests went out in 1,101 ms. The first eight went missing
and the last 64 replies arrived 1,762–1,804 ms after the start of
that group. The longest individual PHY-off interval was 810 ms.
There were no recorded missed beacons or skipped receive positions.
The extra delay needs investigation.

## Reading the measurements

The [trial data](openwrt-ht20.csv) use one row per trial. The first
series compares listen intervals. Boot numbers give the order of completed runs.
Trials 1 and 4 use sleep off. Trials 2 and 3 use maximum sleep.
Each boot checks one association. For this comparison we also
recorded monotonic send and receive times, and read AP counters
over SSH. The standard runner reports the trial results on the console.

- `classic` is 1 for a Linux L2CAP client. `l2cap_trial` measures
  progress at the ESP32 during the trial. `l2cap_run` records the
  laptop's verified total including the four seconds after Wi-Fi
  shutdown. The latter includes time between trials.
- `gateway_before` and `gateway_after` count replies out of five.
  The first check precedes Classic startup. `pass_run` is 1 only
  if all the checks pass, including the gateway and shutdown checks.
  Trial 4 holds the final gateway, L2CAP and pass results.
- The wired host checked each ICMP sequence and payload. The CSV
  gives median, nearest-rank p95 and maximum round-trip times in
  milliseconds per trial. The tables pool individual replies
  from all trials in a cell before calculating p95. Lost replies have no timing sample.
  `peak_pending` includes requests that never got a reply.
- `first_in_burst_lost` counts missing replies to the first request
  in each burst. `lost_before_64` counts consecutive losses at the
  start of a group of whole bursts followed by 64 successful replies.
  The last request in the group must precede the first of these
  replies, with all 64 replies arriving within 100 ms of one another.
  `pairs_before_64` counts such groups with exactly two losses.
- `ap_tx`, `ap_retries`, `ap_failed` and `ap_rx` are differences
  between OpenWrt `iw` station counters for this ESP32. `ap_rssi_dbm`
  is the final signal reading. `busy_pct` uses the change in channel
  busy time divided by the change in active time from the channel
  survey. These samples bracket policy selection and the entire trial,
  including a 1.25-second settling period.
- The remaining [station counters](api.md#diagnostics) cover the
  traffic window on CedarMAC. The peak wait and longest PHY-off time
  are maxima since station start. Other fields are trial differences.
  `sta_unconfirmed` counts transmissions without confirmation.
  `buffered` counts [TIM indications](api.md#diagnostics) for the station.
  `off_us` measures recorded PHY-off time in microseconds. Blank
  fields indicate an unavailable or inapplicable measurement.

Station and AP counters include other traffic. They cannot identify
where a particular ICMP request or reply was lost.
