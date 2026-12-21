# HT20 and Classic Bluetooth on OpenWrt

Across 36 baseline runs on one ESP32, CedarMAC returned
76,444/76,880 Wi-Fi replies and stock ESP-IDF returned 76,837/76,880.
Both drivers kept all eight of their Classic Bluetooth links active
through Wi-Fi shutdown. The [trial data](openwrt-ht20.csv) include
missing replies and failed checks.

In a [separate recovery test](#recovery-after-a-failed-wake), the
M5StickC Plus2 deliberately withheld one wake frame per maximum-sleep
trial. A shorter retry improved delivery over Wi-Fi from 2,790/3,600
to 3,600/3,600. [Ordinary traffic](#ordinary-traffic-after-the-change)
still lost replies. The baseline below used the previous policy.

With maximum sleep, 214 of CedarMAC's 350 missing replies
immediately preceded a group of 64 replies, consistent
with [buffering at the AP](#buffering-during-maximum-sleep). With
Classic active and sleep off, losses concentrated on the
[first request of each burst](#where-replies-went-missing-with-classic).
No CedarMAC trial recorded a TX queue timeout, allocation failure
or ESP-NETIF drop.

| Bluetooth | Sleep | Requests per driver | CedarMAC replies | ESP-IDF replies |
| --- | --- | ---: | ---: | ---: |
| Off | Off | 21,620 | 21,610 | 21,617 |
| Off | Maximum | 21,620 | 21,396 | 21,582 |
| Classic | Off | 16,820 | 16,744 | 16,818 |
| Classic | Maximum | 16,820 | 16,694 | 16,820 |

The totals cover both series, including spaced requests. With Classic,
Linux verified 5,848 numbered L2CAP echoes for CedarMAC and 5,922
for stock. Only one CedarMAC run and eight stock runs passed every
check, including the gateway pings and all four traffic trials.

## Test setup

One M5StickC Plus2 ran CedarMAC and the stock ESP-IDF v6.1.1 Wi-Fi
driver in turn. The AP was a Zbtlink ZBT-WE826 (16M) running OpenWrt
24.10.5 with the rt2800_wmac driver, channel 1, HT20, 100 TU beacons,
WMM and WPA2-CCMP. The sender used Ethernet on the same LAN. The AP
kept its existing configuration and shared the channel with other traffic.
A separate Linux laptop running BlueZ 5.85 initiated the
[Classic L2CAP link](integration.md#linux-classic-client).

Both series used the firmware from `6ee445b`. Follow the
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

Two Wi-Fi-only CedarMAC boots failed to join before any traffic trial.
One at eight beacons timed out in the four-way handshake (reason 15).
The other at ten beacons reported a connection failure (reason 205)
before the second twelve-request run. Both joined on a fresh boot
with the same settings. The tables include only completed runs.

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

In the first series of 16 runs, including the spaced requests below,
CedarMAC returned 28,786/28,880 Wi-Fi replies. Stock ESP-IDF returned
28,872/28,880.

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

## Changing burst size

We repeated the ten-beacon test with `--count 1200` and different
values of `--burst-size`. The wired sender used the same sequence of
payload sizes and the same nominal rate of 60 requests per second.
For each driver, two three-request runs bracketed the repeat at six
requests, with and without Classic. We added four- and twelve-request
controls with Bluetooth off to allow more idle time between bursts.

| Burst | Time between bursts | Most requests in 1,024 ms at this rate |
| ---: | ---: | ---: |
| 3 | 50 ms | 63 |
| 4 | 66.7 ms | 64 |
| 6 | 100 ms | 66 |
| 12 | 200 ms | 72 |

These are counts for the nominal schedule. Delayed delivery and other
traffic can change how many packets wait at the AP. In particular,
50 ms is the [idle period](../components/cedarmac/power_save.c) that
CedarMAC requires after activity before it starts to sleep. A new
three-request burst can keep the station awake.

Each row below covers two boots, including the first series for the
six-request case. Each policy column counts replies out of 4,800.
The last three columns cover only the four maximum-sleep trials.
“Lost before 64” counts missing replies directly preceding a group
of 64 as [defined below](#reading-the-measurements). PHY-off time
is the sum in seconds across the four trials, including the wait
for late replies.

| Station | Classic | Burst | Off | Maximum | Lost before 64 | p95 ms | PHY off (s) |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CedarMAC | Off | 3 | 4,799 | 4,793 | 0 | 20.0 | 9.2 |
| CedarMAC | Off | 4 | 4,795 | 4,784 | 0 | 952.0 | 70.0 |
| CedarMAC | Off | 6 | 4,799 | 4,780 | 20 | 960.0 | 75.4 |
| CedarMAC | Off | 12 | 4,799 | 4,627 | 172 | 930.9 | 73.0 |
| ESP-IDF | Off | 3 | 4,800 | 4,793 | 0 | 94.2 | — |
| ESP-IDF | Off | 4 | 4,800 | 4,789 | 0 | 921.7 | — |
| ESP-IDF | Off | 6 | 4,800 | 4,792 | 0 | 916.3 | — |
| ESP-IDF | Off | 12 | 4,798 | 4,789 | 0 | 942.5 | — |
| CedarMAC | On | 3 | 4,760 | 4,719 | 0 | 808.5 | 30.6 |
| CedarMAC | On | 6 | 4,783 | 4,784 | 14 | 959.3 | 70.7 |
| ESP-IDF | On | 3 | 4,800 | 4,800 | 0 | 58.3 | — |
| ESP-IDF | On | 6 | 4,800 | 4,800 | 0 | 60.8 | — |

### Delivery and time asleep

With Bluetooth off and six requests per burst, all 20 missing replies
at maximum sleep preceded groups of 64. With twelve requests the same
pattern accounted for 172 of 173 losses. Neither setting recorded an
AP transmission failure or a skipped receive position in these trials.

Six of the twelve-request groups lost eight replies each, consistent
with 72 queued requests. The other two lost 56 and 68. In boot 24,
trial 2, replies 600–655 were missing. Replies 656–719 arrived
1,881–1,925 ms after request 600. The longest PHY-off interval was
1,014 ms. The [station recorder](api.md#station-incident-recorder)
showed one transmission without confirmation after a nap in each
of the two trials with a long gap. The recorder did not identify
the frame type.

The three-request trials with Bluetooth off lost seven replies at
maximum sleep, with no group of 64 following the losses. The PHY
was off for just 9.2 s across the four trials, compared with 70.0 s
for four requests per burst. With Classic active the three-request
runs lost 121 of 9,600 replies across both policies, versus 33
for six requests. Smaller bursts did not consistently improve delivery.
Stock lost 11 of 4,800 with twelve requests at maximum sleep and
Bluetooth off. None of the stock losses met the grouping rule in
either series. We have no comparable stock PHY-off data.

### Where replies went missing with Classic

Across both series with Classic active and sleep off, CedarMAC lost
66 of 3,600 replies to first requests and eight of 13,200 replies to
later requests. The first-position losses occurred at all eight
payload sizes. Spaced requests are excluded from this comparison.
In the trials with a Bluetooth-off control at the same interval and
burst size, 57 of 2,800 first replies went missing with Classic and
three of 2,800 without it. Stock ESP-IDF with Classic lost zero of
3,600 first replies and two of 13,200 later replies.

Of those 66 bursts, one lost every reply. In the other 65 the
first reply to any later request arrived 104–172 ms after the burst
started. CedarMAC skipped 66 receive positions, including 25 on
[reorder timeout](../components/cedarmac/rx_window.h). OpenWrt counted
88 failed transmissions. With Bluetooth off, all eight bursts that
lost their first reply also waited over 100 ms for the next one,
even with zero receive skips and zero AP transmission failures.
These are trial totals. A delay alone does not identify which
direction lost a packet.

For [coexistence testing](integration.md#optional-classic-scheduler),
check receive timing around the start of a burst alongside AP retries
and the station's reorder counters. The measurements do not establish
whether the scheduler, air traffic or another factor caused a particular
loss.

## Reading the measurements

The [trial data](openwrt-ht20.csv) use one row per trial. The first
series compares listen intervals and the second varies the number
of requests per burst. Boot numbers give the order of completed runs.
Trials 1 and 4 use sleep off. Trials 2 and 3 use maximum sleep.
Each boot checks one association. We recorded monotonic send and
receive times and read counters from the AP over SSH. For a new
run, add [`--timings run.csv`](sleep.md#existing-wpa2-ap-burst-test)
to save sender timings. Collect AP counters separately.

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

## Recovery after a failed wake

The long delays in [two twelve-request trials](#delivery-and-time-asleep)
led us to check how long CedarMAC waited after a failed wake. The old
policy waited one second before sending another Null Data frame with
the Power Management bit clear. At 60 requests per second that can
add 60 frames to an AP's queue.

In trials 2 and 3 only, [test firmware on the ESP32](sleep.md#check-recovery-after-a-failed-wake)
withheld one wake submission after a beacon indicated waiting unicast.
The board timed the next request to send the frame. All other traffic
used the radio as usual. A transmission can
reach the AP even if the station never receives an acknowledgment.

The previous image (`206c173`) and the patched image (`0e2aa52`) used
identical build settings. We ran five boots per image in the same
order on the same board, with Classic on for the third and fifth.
The sender used `--listen-interval 8 --count 360 --wake-check` with
six requests per burst. At eight beacons an ordinary nap leaves room
for another burst in a 64-frame queue.

The AP rebooted during the initial attempt at the fifth patched
boot. The read of AP counters failed after two trials. The cause of
the reboot is unknown. We excluded the incomplete boot and repeated
it after SSH and the channel 1 HT20 network returned.

Each row pools equal numbers of sleep-off and maximum-sleep trials.
Retry and first reply times are ranges in milliseconds for maximum
sleep. First reply measures elapsed time from the first request to
the first verified reply of any sequence.

| Policy | Classic | Trials per setting | Off | Maximum | Retry (ms) | First reply (ms) | L2CAP |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Previous | Off | 6 | 2,160/2,160 | 1,647/2,160 | 1,000.12–1,009.99 | 1,765–3,799 | — |
| Previous | On | 4 | 1,438/1,440 | 1,143/1,440 | 1,000.76–1,008.48 | 1,757–3,791 | 689 |
| Patched | Off | 6 | 2,159/2,160 | 2,160/2,160 | 12.20–18.60 | 30–843 | — |
| Patched | On | 4 | 1,436/1,440 | 1,440/1,440 | 10.49–18.83 | 745–834 | 700 |

The previous policy took 1,000–1,010 ms to retry in all ten trials
with an injected failure. In those trials 764 of the 810 missing replies came before
the first sequence that returned. The [patched policy](sleep.md#packet-delivery)
scheduled one retry after 10 ms and requested it in 10.49–18.83 ms.
The sender verified all 3,600 replies in those ten trials. The station
counted 15 failed wakes, including the ten injected failures, and
scheduled ten early retries.

The timing check measures the next request from the policy. It
cannot tell when the AP cleared its power-save flag. The result
also leaves the earlier losses in ordinary traffic unexplained.
Sleep-off trials still lost two replies before and five after the
change. Both images returned all 50 gateway pings.

The separate [wake trial data](openwrt-wake.csv) restart boot numbers
at 1. `old` and `new` identify the previous and patched policies.
`wake_check` is 1 only when a failure was requested in that trial.
`retry_us` is the observed delay in microseconds. `initial_lost`
counts consecutive missing replies from sequence zero.
`first_reply_ms` measures time to the first reply. The other columns
follow the [baseline definitions](#reading-the-measurements) and
[power-save counters](api.md#diagnostics).

### Ordinary traffic after the change

We then ran eight more boots of the patched image with `--count 1200`
without withholding any wake frames. The last four boots used twelve requests
per burst, twice each at ten and eight beacons. At eight beacons,
five such bursts fit in 819.2 ms, or 60 requests on the nominal
schedule. At ten beacons, six bursts fit, or 72 requests.

The columns from “Lost before 64” through p95 cover maximum sleep only.
[Wake failures and early retries](api.md#diagnostics) count notifications
without confirmation and the subset that scheduled an early retry.

| Beacons | Classic | Burst | Off | Maximum | Lost before 64 | Wake failures | Early retries | p95 ms | L2CAP |
| ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 8 | Off | 6 | 2,398/2,400 | 2,392/2,400 | 0 | 3 | 0 | 748.5 | — |
| 10 | Off | 6 | 2,399/2,400 | 2,389/2,400 | 8 | 3 | 1 | 947.1 | — |
| 8 | On | 6 | 2,386/2,400 | 2,397/2,400 | 0 | 2 | 0 | 754.7 | 763 |
| 10 | On | 6 | 2,386/2,400 | 2,389/2,400 | 2 | 3 | 0 | 953.3 | 768 |
| 8 | Off | 12 | 4,798/4,800 | 4,776/4,800 | 0 | 2 | 0 | 724.5 | — |
| 10 | Off | 12 | 4,800/4,800 | 4,759/4,800 | 40 | 1 | 0 | 953.8 | — |

At six requests per burst, the four patched runs returned
19,136/19,200 Wi-Fi replies across both policies. The same four
settings in the [baseline](#matched-runs) returned 19,129/19,200.
We ran each setting once per version at different times, with an
AP reboot between versions. These totals do not establish a general
improvement in delivery.

With Classic and sleep off, 22 of the 28 losses occurred on the first
request of a burst. The two Classic links carried 1,531 verified L2CAP
echoes and stayed up through Wi-Fi shutdown. The six-request trials
recorded 11 unconfirmed wakes and one early retry. A wake can also
be requested by local traffic or after a failed entry into power save.

One ten-beacon Wi-Fi-only boot reported a connection failure (reason
205) before the six-request trials. It joined on a fresh boot.

With twelve requests per burst at ten beacons, 40 of the 41 missing
replies at maximum sleep came in groups of eight followed by 64
replies. The station recorded no early retry or skipped receive
position in these trials. The AP reported no failed transmissions.

At eight beacons, 4,776 of 4,800 replies arrived at maximum sleep.
All 24 losses came from two entire bursts, sequences 360–371 and
792–803 in boot 18, trial 3. The AP reported 24 failed transmissions
and the station skipped 24 receive positions. Neither a missed
beacon nor a failed wake was recorded in that trial.
The station recorded 68.4 s with the PHY off at eight beacons and
72.9 s at ten. Both settings used the same nominal request rate.

Across the eight boots the station returned 38,269/38,400 Wi-Fi
replies and all 80 gateway pings. No run passed the zero-loss check.
None of the 4,897 waits for TX queue space expired. No allocation
failures, TX queue drops or ESP-NETIF drops were recorded.
