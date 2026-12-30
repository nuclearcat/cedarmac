# Finding the configured access point

The default station scans before joining and after a link loss. It selects the first
compatible access point (AP) for the configured SSID and security mode.
For scan records, RSSI ordering, completion events and explicit connection
control, see the [ESP-IDF application API](api.md#scans-and-joining).
For the default station, see the
[setup instructions](guide.md#active-and-passive-scanning).

## Channel selection

| Configuration | Order |
| --- | --- |
| Channel 0 | 1 through 11, then repeat |
| Fixed channel | Stay on that channel |
| Preferred channel with fallback | Start there, then cycle through 1–11 and the preferred channel, visiting each once per pass |

For example, a preferred channel of 13 gives 13, 1, 2, …, 11, 13.
With fallback enabled, a reconnect starts on the last channel tried.
Only use channels permitted for your location.

In [simultaneous station and AP mode](softap.md#simultaneous-station-and-ap),
the station is limited to channels 1–11. Once the local AP starts, all
reconnects stay on its primary channel so clients keep receiving beacons.

Passive is the default. With active scanning enabled, the radio task
tunes the primary channel and queues one broadcast Probe Request on
channels 1–11. On channels 12 and 13 it only listens. Channel 14 is
unsupported. This follows the channel split in the ESP-IDF
[automatic country policy](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html).
These defaults describe the standalone station. The [ESP-IDF application
API](api.md#country-settings) also accepts a country and channel range.

The station can join as soon as it receives a matching offer. Otherwise
it allows 120 ms after queuing a probe when changing channels, using the
[ESP-IDF active scan default](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/station-scenarios.html).
Passive visits and fixed-channel visits last 350 ms. A busy transmit
queue or an authentication backoff leaves the station listening without
sending a probe. Scheduler delays can extend a visit.

With [disconnected sleep](sleep.md#sleep-between-scans) enabled, an
unsuccessful pass ends after the last eligible channel's full visit.
A fixed channel takes one visit per pass. A wildcard scan on channels
1–11 with every request queued takes about 1.32 seconds per pass, plus
radio and scheduling overhead. The first retry adds a one-second wait.
The wait doubles up to eight seconds. A new pass starts on the same
channel as the last pass unless a join attempt changes the starting
channel. The receiver stays awake throughout each visit.

## Saved networks

The standalone station can [save up to four networks](guide.md#saved-station-networks).
By default it starts with entry 1 and gives each entry one complete scan pass.
Signal selection, when enabled, ranks APs within one entry. A weaker
AP on a higher-priority network takes precedence over a stronger AP
on a fallback network. Directed probes can reveal the names of all
networks visited.

If an AP is absent, the next entry gets a turn immediately. A failed
authentication or handshake also advances the list while preserving
the applicable retry delay and TKIP countermeasures. Between entries
the station clears session keys, candidates and pending probe state.
After a full unsuccessful round it goes back to entry 1, observing
the configured [scan backoff](sleep.md#sleep-between-scans).

After link loss the last working entry gets the first attempt, followed
by the remaining entries in priority order. An active local AP keeps
the station on its shared channel across every entry. The station
never falls back from a saved network to the menuconfig open SSID.

Enable `CONFIG_CEDARMAC_MULTI_SCAN` for one pass over the union of the
saved channels. Each profile keeps its own channel restrictions. A
wildcard probe covers all visible names. In directed mode, the station
sends each eligible name on each active channel, including lower-priority
names. Choose passive or wildcard scanning to avoid disclosing them.

The station can join the first profile immediately. Other profiles retain
only candidate addresses, channels and ranking. Before joining a fallback,
the station revisits its channel to confirm the AP and security settings.
Four absent networks on channels 1–11 take 11 active dwells instead of 44,
or 1.32 s versus 5.28 s at 120 ms each in the host timing model. These
figures exclude tuning, queue delays, confirmation and authentication.

In the default mode on two M5StickCs the station exhausted both entries with the AP off,
then joined the second network (hidden). After each AP shutdown the
reference board started the other network. The station went from entry
2 to 1 and back to 2 without a reset. Each join completed WPA2 and
DHCP with 3/3 gateway replies and 5/5 pings from the AP.

## Signal selection

Enable `CONFIG_CEDARMAC_STRONGEST_AP` on the default station or request
`WIFI_ALL_CHANNEL_SCAN` and `WIFI_CONNECT_AP_BY_SIGNAL` in the
[application profile](api.md#scans-and-joining). Both use the configured
channel order. On a fixed channel only APs on that channel compete.

1. Finish a complete pass. Keep up to eight different BSSIDs with a
   matching SSID, security mode and usable rates. The application can
   also specify a BSSID and minimum RSSI. An open AP cannot win a WPA2
   search. No handshake state is created while ranking offers.
2. Order the candidates by their best observed RSSI. Equal values keep
   discovery order. Revisit the winner's channel and require a fresh
   matching offer before authentication. This checks the AP's current
   settings without keeping old frame buffers.
3. If that visit expires, confirm the next candidate. The standalone
   station uses its existing retry policy after a failed connection.

### Candidate retries

For `esp_wifi_connect()`, `failure_retry_cnt` allows 0–255 extra attempts
per BSSID. `WIFI_FAST_SCAN` starts the first join as soon as a compatible
AP responds. A retry revisits that AP on its channel, even if another
AP with the same SSID has a stronger signal. If the selected AP disappears
or exhausts its retries, the connection attempt ends. Set the count to
zero for a single attempt.

With the API's all-channel scan, `WIFI_CONNECT_AP_BY_SECURITY` ranks
compatible offers by the authentication suite the station would use.
A passphrase can prefer SAE over WPA2-PSK even if the WPA2 AP is louder.
A precomputed key cannot select SAE. An explicit legacy WPA profile
stays on WPA and an open profile stays on open networks. The best signal
breaks ties within one rank. An offer that lost its preferred suite at
confirmation is skipped.

`WIFI_ALL_CHANNEL_SCAN` advances to the next ranked BSSID after exhausting
the current one, even when the retry count is zero. In both modes, each
retry waits out the previous rejection or handshake delay and requires a
fresh matching beacon or probe response. A missing AP costs a confirmation
dwell. The station discards the list and remaining retries on success.
Explicit joins from a saved scan result remain pinned to the caller's choice.

In the [two-board test](api.md#two-board-wi-fi-test)
with `--case strongest`, CedarMAC joined
the reference hidden WPA2 AP twice, including DHCP, pings both ways
and buffered traffic with maximum modem sleep. The ESP-IDF station also
joined the visible CedarMAC AP twice using its all-channel scan.

The [host tests](../tests/join_test.c) supply competing AP records,
security changes, a missing winner, late replies and ties. They check
zero, one and two extra attempts on ranked candidates after a rejection
or timeout and up to 255 retries on the first fast-scan match. The
[software comparison with stock ESP-IDF](idf-behavior.md#connection-retries)
counts authentication attempts against a virtual WPA2 AP.

### Fast-scan retries on two boards

Flash the [CedarMAC and stock test images](api.md#two-board-wi-fi-test)
on two original ESP32s. Keep the default info-level logging enabled.
Run the [paired test](../tests/wifi_pair.py) with the matching ports.

```sh
python tests/wifi_pair.py --case fast-retry --cedar /dev/ttyACM0 --reference /dev/ttyACM1
```

Each board takes a turn as the station. Each trial resets both boards,
uses a fresh RAM-only profile and calls `esp_wifi_connect()` once.
The [firmware](../tests/wifi_pair.c) reads back the scan method and
retry count, then reports the disconnect reason, associations, leases
and elapsed milliseconds. The runner counts entries into authentication
in the station log. Multiple requests within one attempt count once.

| Trial | Extra retries | Expected result |
| --- | ---: | --- |
| Matching WPA2 profiles | 2 | One authentication, one association, a DHCP lease and five ping replies in each direction |
| Missing AP | 2 | No authentication and `WIFI_REASON_NO_AP_FOUND` (201) |
| Different temporary test passphrases | 0, 1, 2 | One, two and three authentication starts respectively, then a disconnect without a lease |

The failure trials record the hardware reason and timing independently
of the [emulator results](idf-behavior.md#connection-retries). Hardware
verification is pending.

### Two APs sharing a name

Use the same paired images and a spare, disconnected Linux Wi-Fi
adapter supporting WPA2 and WPA3 AP mode on channel 6. The Python
interpreter needs pyserial and dbus-python with permission to activate
a NetworkManager connection. Run
`python tests/wifi_pair.py --case security-sort --wifi-device wlan1`
with the appropriate interface and serial ports. The boards and the
temporary, unbridged Linux AP share a random profile. The Linux AP has
IP disabled. The test releases its volatile profile after each trial.

On two M5StickC Plus2 boards using ESP-IDF v6.1.1 and the station
selection code from `4bdc4a9`, the station confirmed both candidates
and selected WPA3 in all four joins. The stock ESP32 WPA3 AP was
52 and 54 dB stronger than the Linux WPA2 AP. Both joins completed
DHCP and five pings. After swapping the two APs' security modes the
Linux WPA3 AP was 53 and 52 dB **weaker**. Both joins still completed
SAE association. These last two checks end at the link layer. The
radio test verifies the initial retry budget of two at confirmation.
The host tests exercise exhaustion and fallback.

## Matching a response

The [request builder](../components/cedarmac/join.c) uses the station MAC as source,
broadcast receiver and BSSID, legacy rates, current channel and optional
HT and WMM capabilities. A wildcard probe carries a zero-length SSID.
Directed mode sends the configured name in cleartext even when the AP is
absent. Neither mode includes the network key.

The [station](../components/cedarmac/station.c) accepts Probe Responses only during the
visit in which the request was queued. A response must address this station,
identify a single AP, advertise a nonzero beacon interval and usable rates,
and identify the current channel through DS Parameters or HT Operation.
Both beacons and responses must match the configured SSID and pass the
same security and HT checks. A matching beacon can win the race.

For a hidden AP, the directed response must contain the exact name.
Once associated, the station also accepts beacons whose SSID element is
empty or filled with zeros from that same BSSID. Those beacons refresh
the link timer and provide Traffic Indication Map (TIM) information for
[modem sleep](sleep.md). A late Probe Response can do neither.

## Channel switches

While associated, the station accepts Channel Switch Announcements
(CSA) and Extended CSA from its current AP in validated beacons and
in spectrum management or public action frames. It follows the target
primary at 20 MHz. A fixed channel or an active local AP keeps the
station on its configured channel. Channels 12 and 13 require explicit
selection in standalone builds or an applicable country setting in the
API build. Conflicting elements, invalid targets and waits
longer than 30 seconds are ignored.

The [countdown](../components/cedarmac/channel_switch.c) uses the AP's beacon interval.
Count 1 means the next beacon boundary and count 0 allows an immediate
move. Mode 1 suspends new transmissions while counting down. The station
stays awake and waits for outstanding DMA to finish before retuning.
It keeps its AID, encryption keys, replay counters and DHCP lease.
The new primary must be confirmed by a matching beacon within four
beacon intervals (at least 500 ms), subject to the link timeout.
Otherwise normal link loss handling takes over.

The [application API](api.md#radio-and-events) reports
`WIFI_EVENT_HOME_CHANNEL_CHANGE` at retune. Its TSF estimate restarts
on the next accepted beacon. PMF protects robust action frames. Ordinary
beacons remain unauthenticated, including their switch announcements.

In the [two-board tests](api.md#two-board-wi-fi-test) the CedarMAC
SoftAP announced five beacon intervals before each move from channel
6 to 1 and back. The ESP-IDF and CedarMAC stations each followed
both moves on one WPA2 association. Each observed one channel event
per move, kept the same AID and passed all 20 post-switch pings.
Changing the configuration of the running ESP-IDF reference AP
disconnected its client in a separate trial. The CedarMAC extension
provides an explicit way to test a switch with clients still associated.

## Roaming

Roaming looks for another BSSID on the **same network**. It does not
change saved networks. To trigger a search automatically, enable
`CONFIG_CEDARMAC_ROAMING` in menuconfig. It is off by default. The
station uses a smoothed signal reading, three consecutive weak samples
and a five-second minimum stay after connection. The default threshold
is −75 dBm. The next AP must be at least 8 dB stronger. Change these
with `CONFIG_CEDARMAC_ROAM_THRESHOLD` and `CONFIG_CEDARMAC_ROAM_GAIN`.
Automatic attempts are spaced at least 30 seconds apart.

The [radio task](../components/cedarmac/roam.c) visits the home channel first. Before
leaving it sends a power-save Null Data frame and waits for an ACK.
It returns between visits, clears power save and allows traffic for
60 ms. Discovery uses the configured scan mode. Normal active visits
last 80 ms and passive visits last 160 ms. A request for a particular
BSSID allows 300 ms per visit. Traffic can be delayed during a visit.
The survey has an eight-second limit.

A candidate must advertise the exact network name, a permitted primary,
usable rates and matching security. A current CCMP connection cannot
move to TKIP-only encryption. A missing candidate or a failed buffering
request leaves the current link in place. For a signal-based move the
station confirms the best eligible candidate with a fresh offer.
It sends a Reassociation Request naming the previous AP and negotiates
new keys on a protected network. Once the transition starts, a failed
join is handled as link loss. The APs must share the same IP subnet
for the existing lease to remain usable.

On two M5StickCs, the [paired test](api.md#two-board-wi-fi-test)
first surveyed the other channels with no eligible alternative and
verified traffic on the original link. It then requested a specific
BSSID. The second board restarted its WPA2 AP with the new address and
the same network profile. The station kept its DHCP lease and passed
five pings in each direction after both moves.

| Move | Replies to 40 probes spaced 50 ms apart | Gap across the move |
| --- | --- | --- |
| Channel 6 to 6 | 39 | 150.5 ms |
| Channel 6 to 11 | 38 | 257.6 ms |

Each row records one run. The gap includes AP restart and time between
probes. The [host test](../tests/softap_test.c) uses two simultaneous
AP instances. The boards used one physical AP with successive BSSIDs.

One later same-channel run failed during key negotiation (reason 204).
The log did not identify the cause. In a separate host test, a busy
control queue reproduced an immediate handshake failure. The station
now holds one initial, unencrypted EAPOL-Key reply for up to 100 ms,
within the original handshake deadline. IP traffic stays blocked until
the radio accepts the final reply. Shutdown, timeout and link loss
discard any held frame. The [paired test with a busy queue](api.md#testing-a-busy-transmit-queue-during-wpa2-joins)
checks both replies on the boards.

## 802.11k neighbor reports

When automatic roaming is enabled, the standalone station can ask the
current AP for neighbors in the same network before a survey. This
option is `CONFIG_CEDARMAC_NEIGHBOR_REPORTS`. An [ESP-IDF application](api.md#neighbor-reports)
can opt in per connection and request reports itself.

The request goes to the current BSSID and names the current SSID.
An answer must come from that AP, match the dialog token and contain
complete information elements. The [parser](../components/cedarmac/reports.c) checks
the entire report and retains up to eight distinct 2.4 GHz neighbors.
The station visits its home channel, then suggested channels, then the
rest of the permitted channels. A report cannot enable a new channel
or authorize a move. Every candidate still has to pass the profile and
security checks using a freshly received frame.

Hints expire after 30 seconds or on a change of association. If an AP
does not advertise neighbor reporting, the station starts the usual
survey straight away. A missing answer costs up to one second once
the request has gone out. Another automatic query waits 30 seconds.

## 802.11k measurements

The optional [measurement API](api.md#link-and-beacon-measurements)
uses a single request per dialog. It works on the associated channel.
The AP requests only its own BSSID. A station answers the current AP
and never leaves the channel to collect samples.

| Measurement | CedarMAC station response |
| --- | --- |
| `CEDARMAC_MEASURE_LINK` | Transmit power setting in dBm, request RSSI expressed as RCPI and link margin relative to −96 dBm |
| `CEDARMAC_MEASURE_TABLE` | Last validated serving beacon on this channel, less than three beacon intervals old |
| `CEDARMAC_MEASURE_PASSIVE` | First matching beacon received during the requested interval, with an estimated start TSF |

A passive request from CedarMAC lasts two beacon intervals plus five
time units (TU), capped at 1000 TU. One TU is 1024 µs. The passive
station stays awake. It reports an empty result when it did not see a
beacon in that window. The table mode does not initiate a new scan.
Only fixed report fields are available. Active measurements, off-channel
reports, repeated or delayed measurements and full beacon bodies are
outside this implementation.

## 802.11v BSS transitions

Enable `CONFIG_CEDARMAC_BSS_TRANSITION` on a standalone station to
consider a move suggested by the current AP. This is independent of
signal-triggered roaming and off by default. Only enable it on a
network you trust. With [PMF](api.md#protected-management-frames)
negotiated, CedarMAC requires a protected BSS transition request.
Otherwise address and dialog checks cannot authenticate a request.

The [transition code](../components/cedarmac/transition.c) checks unicast requests,
the candidate lifetime in beacon intervals and any earlier
disassociation deadline. The station tries eligible listed BSSIDs
in preference order and skips a zero preference. A listed candidate
can bypass the normal signal improvement test, for example to balance
load. The station still requires a fresh matching offer with the
configured security and signal floor. An unrestricted request without
a list uses normal signal-based selection.

Before committing the move, the station returns home and reports
the verified target. It waits for the AP to acknowledge acceptance.
A stale candidate, a missing reply ACK or a request to leave the
network keeps the station on the original AP. The AP can still
disconnect a station independently.

In the [paired acceptance test](api.md#testing-an-accepted-transition-with-two-boards)
the AP board briefly advertises its next BSSID on the same channel.
The station confirmed that target and accepted both a reply to its
query and an unsolicited request. The AP verified the target in the
response before changing its address. Both moves used FT-PSK, kept
one lease and passed ten pings after the move.

## 802.11r fast BSS transitions

Enable `CONFIG_CEDARMAC_FAST_TRANSITION` on a standalone station or
set [`ft_enabled` in the station profile](api.md#fast-transitions).
The default is off. With it enabled, the station prefers FT-PSK on
a WPA2 AP advertising a mobility domain and CCMP for both unicast
and group traffic. It can still join an ordinary WPA2 network.

The first connection uses a four-way handshake. On a subsequent move,
the [supplicant](../components/cedarmac_wpa/personal.c) keeps the
domain state in RAM, discards the previous traffic keys and exchanges
FT Authentication and Reassociation frames directly with the target.
The station requires the same network, domain and compatible security.
An incompatible offer leaves the current connection alone. A failed
exchange after leaving the old AP clears the keys and ends the join.

The [SoftAP](../components/cedarmac_wpa/ap_auth.c) uses hostap's local
FT-PSK derivation. Use distinct AP addresses, the same domain bytes,
SSID and WPA2 key, and a common IP subnet. The AP address is its
key holder identifier. This implementation supports over-the-air
FT-PSK and [FT-SAE](#ft-sae). FT over the distribution system,
inter-AP key transport and enterprise FT are unsupported.

The [host test](../tests/softap_test.c) uses two simultaneous APs,
returns to the first AP while it still has a client entry and moves
again. It checks data in both directions and group delivery, lost
authentication and reassociation responses, expired requests and
incomplete replies. During FT the AP keeps one request and its reply
per client. An identical retry receives the same reply without a new
key installation or a later deadline. The AP releases the copy on
the next handshake step, protected traffic, departure or timeout.

The station in the test also uses an 802.11k report to build an 802.11v
query, waits for acknowledgment of its acceptance and completes the
suggested move with FT-PSK.
The new AP has no neighbor list, so the station clears the old hints.

On two M5StickCs both endpoints reported an initial FT-PSK association
and then an FT handoff. The station kept one DHCP lease. After each
move it passed five pings in each direction. These are single runs
with the [same setup as the ordinary roaming test](#roaming).

| Move | Replies to 40 probes spaced 50 ms apart | Gap across the move |
| --- | --- | --- |
| Channel 6 to 6 | 39 | 254.1 ms |
| Channel 6 to 11 | 38 | 277.2 ms |

The measured gap includes the AP restart, probe timing and queueing.
It cannot isolate the cost of authentication. The test verifies
the negotiated method and traffic continuity across a BSSID change.

### FT-SAE

For WPA3-Personal set `ft_enabled` in the [ESP-IDF station
profile](api.md#fast-transitions). The station negotiates FT-SAE when
the AP offers it with a mobility domain, CCMP and protected management
frames. The initial join performs SAE and a four-way handshake. The
supplicant retains the domain state in RAM. A handoff requires the same
domain and FT-SAE suite. An ordinary SAE connection uses its own
[session cache](api.md#sae-session-caching).

The WPA3-only SoftAP supports **two BSSIDs under one local controller**.
The first BSSID identifies the R0 key holder. Each BSSID acts as its own
R1 key holder. Hostap manages the domain cache with space reserved for
four roaming clients. The one-hour lifetime starts at the initial SAE
association and does not restart on a move. The controller can restart
its AP with the second address while keeping the same profile. To use
a different pair, reset the domain while stopped. Separate devices
need a controller with key distribution, which CedarMAC does not provide.

The host tests run both APs at once on channels 6 and 11. They exercise
hunting-and-pecking and hash-to-element, traffic in both directions,
group delivery, return visits and cache expiration. The paired
`ft-sae` test uses one M5StickC Plus2 as the station and a second as
the AP, alternating its BSSID on channel 6. Two runs on ESP-IDF 6.1.1
completed six handoffs. Each run kept one DHCP lease. After each move
all ten pings passed. The continuous probe stream received 38 of 40
replies on each move. The 256–272 ms reply gaps include the AP restart.

## Verification

`./tests/run.sh` checks the request bytes, channel order, passive-only
channels, queue pressure, retries and invalid responses. The hidden AP
fixtures exercise directed discovery, association, both forms of blank
beacon, TIM delivery and reconnect. The hostapd tests exercise protected
joins and key renewal. In the [two-board test](api.md#hardware-results),
the CedarMAC station found a hidden WPA2 AP running Espressif's driver,
joined twice, acquired leases and received buffered traffic in maximum
modem sleep with an eight-beacon listen interval.

Use `python tests/serial_test.py --security wpa2 --expect ping --require-probe`
to require discovery by Probe Response on the association that reaches
DHCP and gateway ping. Omit `--require-probe` to include successful beacon
fallbacks. The `Found` message counts requests accepted by the transmit
queue since the last scan restart. Its timer includes waits between
passes and ends at AP selection, before authentication, key negotiation
and DHCP.

## ESP32-PICO-D4 results

The comparison used revision `66d0da9`, ESP-IDF v6.1.1, WPA2-CCMP, HT20
and the same visible AP on channel 11. Both configurations started on
channel 13 and then checked channels 1–11. Maximum modem sleep with a
ten-beacon listen interval was enabled. Each row summarizes three serial
resets after the first post-flash check.

| Mode | First discovery times | Median time to DHCP | Gateway replies |
| --- | --- | --- | --- |
| Passive | 4.050, 4.043, 3.945 s | 6.13 s | 9/9 |
| Wildcard active | 1.649, 1.696, 1.689 s | 5.37 s | 9/9 |

Times start at the first scan. The DHCP measurements use serial timestamps
and include retries. Each active sweep queued eleven probes. A probe
response selected the AP in two runs and a beacon selected it in one.
All three active runs needed a second visit to channel 11 after the first
four authentication requests timed out. Each retry queued one more probe
and rediscovered the AP within 9 ms. The passive runs needed three
authentication requests each. Neither mode reported a busy control queue.
This small sample measures one AP and channel order. Results will depend
on where the AP is in the scan order and how quickly it answers.
