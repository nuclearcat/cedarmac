# Roadmap status

**23 of 29 items are complete**, including all nine P2 items. Five remain
open and the Arduino package is deferred. The numbers below match the
[roadmap checklist](TODO.md#progress-checklist). The [hardware test index](TESTING.md)
lists the ESP32 boards, test setups and results for individual features.

| Priority | Completed | Remaining |
| --- | --- | --- |
| **P0** Production readiness | #1 NVS profiles · [#3 Wi-Fi replacement checks](SECURITY.md) · [#4 ESP-IDF behavior comparison](docs/idf-behavior.md#priorities) · [#5 Two-client SoftAP](docs/softap.md#two-client-test) | [#2 HT20 burst loss with maximum modem sleep](docs/sleep.md#packet-loss-after-joining) |
| **P1** Applications | #8 Deep sleep with fast reconnect · #9 Manual light sleep · #11 Enhanced Open · [#12 AP timing and rekeying](docs/softap.md#ap-timing) · [#13 Connection retries and AP selection](docs/scan.md#candidate-retries) | [#7 Sustained Wi-Fi traffic with Classic Bluetooth](docs/integration.md#classic-interoperability-results) · #10 WPA2/WPA3-Enterprise · [#6 Arduino and WiFiMulti](https://github.com/nuclearcat/cedarmac/issues/13) (deferred) |
| **P2** MAC, power saving and roaming | #14 Multiple Block ACK agreements · [#15 Configurable RX windows](docs/ht.md#receive-window-size) · #16 Paired A-MSDU TX<br>[#17 WMM queues](docs/ht.md#station-priorities) · [#18 U-APSD](docs/sleep.md#u-apsd) · #19 SoftAP HT40 and A-MPDU<br>[#20 FT-SAE](docs/scan.md#ft-sae) · #21 802.11k measurements and MBO · [#22 Unicast fragmentation](docs/ht.md#fragmentation-and-reassembly) | None |
| **P3** Networking | [#24 APSTA routing and NAT](docs/softap.md#ipv4-routing-and-nat) · [#26 Two virtual SoftAP SSIDs](docs/softap.md#two-virtual-softap-networks) · [#27 Client limits and airtime scheduling](docs/softap.md#per-client-downlink-limits-and-airtime) · [#28 Multicast to unicast](docs/softap.md#multicast-to-unicast) · [#29 Optional station protocols](docs/integration.md#station-protocol-costs) | [#23 WDS with two wired clients](docs/wds.md#volunteer-hardware-check) · [#25 Linux IBSS interoperability](docs/ibss.md#volunteer-hardware-check) |

**ESP32 hardware tests.** The [two-client test](docs/softap.md#two-client-test)
filled both configured slots and checked isolation, forwarding, sleep
delivery, group rekeying and slot reuse. Two M5StickCs and a Linux laptop
completed [encrypted ESPTouch v2 provisioning](docs/smartconfig.md#laptop-and-two-esp32-boards)
over the air.

**ESP-IDF behavior.** Two boards verified [SoftAP startup events](docs/idf-behavior.md#board-check)
and [live transmit rates](docs/idf-behavior.md#transmit-rate-on-hardware).
In the separate [v6.1.1 software comparison](docs/idf-behavior.md#results),
the baseline test matched 400 of 417 calls and 30 of 32 event sequences.
With [AP compatibility](tests/idf_behavior/ap-compat.defaults) and the
[40 MHz preference](tests/idf_behavior/ht40.defaults), 413 calls and all
32 sequences matched. Four stages differed in secondary-channel fields.
All four different return codes involved the [full transmit-rate setter](docs/idf-behavior.md#transmit-rate-on-hardware).

**Application compatibility.** The [broader audit](docs/idf-compatibility.md)
now counts 145 stock-only functions across 18 headers, including 103 for
ESP-MESH and Wi-Fi Aware. All seven [low-level interface helpers](docs/api.md#low-level-wi-fi-drivers)
link with static IPv6 neighbors enabled. [Default AP client IPv4 lookup](docs/idf-compatibility.md#softap-client-addresses)
matched the DHCP event on two boards with one client. Software tests
also checked ARP fallback and isolation between SSIDs. Ten of 18 SDK examples
built with their own defaults, including [both roaming examples](docs/idf-compatibility.md#sdk-examples)
that passed startup checks in software. Enabling SmartConfig added
one. The [compatibility follow-ups](TODO.md#esp-idf-compatibility-follow-ups)
and [Wi-Fi Easy Connect milestones](TODO.md#wi-fi-easy-connect-milestones)
sit outside the 29 numbered items.

**Maximum modem sleep.** The [paired HT20 burst test](docs/sleep.md#paired-ht20-burst-test)
returned 720/720 replies with sleep off and 720/720 with maximum sleep.
The [Linux AP retest](docs/sleep.md#retest-with-wmm-and-dfs) returned
2,400/2,400 in each mode with no queue or ESP-NETIF drops.
On [OpenWrt with Bluetooth off](docs/openwrt.md#matched-runs), CedarMAC
returned 4,798/4,800 with sleep off and 4,780/4,800 at maximum sleep.
In the [burst-size comparison](docs/openwrt.md#changing-burst-size),
the sender saw six groups of 72 requests where the first eight
replies went missing and the last 64 arrived together. This fits the AP's
[64-frame buffer](docs/openwrt.md#buffering-during-maximum-sleep).
The station now retries once after 10 ms if its first wake notification
fails with unicast waiting. In the [controlled test](docs/openwrt.md#recovery-after-a-failed-wake)
the ESP32 withheld one wake frame per maximum-sleep trial. Delivery
over the air improved from 2,790/3,600 to 3,600/3,600.
[Repeating the ordinary six-request bursts](docs/openwrt.md#ordinary-traffic-after-the-change)
returned 19,136/19,200 across both Bluetooth settings, compared with
19,129/19,200 before the change.
Packet loss on the original external AP remains unexplained.

**Classic Bluetooth.** The [experimental scheduler](docs/integration.md#optional-classic-scheduler)
uses ESP-IDF's proprietary `libcoexist.a` and is off by default. With one
Linux L2CAP client and a separate ESP32 AP, both startup orders passed
and [six burst runs](docs/integration.md#classic-interoperability-results)
returned 2,880/2,880 Wi-Fi replies. In [longer runs across three channels](docs/sleep.md#matched-channel-tests),
CedarMAC returned 14,394/14,400 replies on the ESP32 AP and 14,247/14,400
on Linux with Classic active. With Bluetooth off it returned all 14,400
on each AP. Most losses occurred with modem sleep off. On the
[OpenWrt AP](docs/openwrt.md#matched-runs) with Classic active at eight
and ten beacons, CedarMAC returned 9,551/9,600 and stock Wi-Fi returned
9,598/9,600. Both drivers kept the L2CAP link active. In both OpenWrt
series combined, the [first request of a burst](docs/openwrt.md#where-replies-went-missing-with-classic)
accounted for 66 of 74 missing replies with Classic active and sleep off.
[Classic on both ESP32 boards](docs/integration.md#classic-on-both-esp32-boards)
also exposed join failures and a dependence on which board opened the link.

**Driver integration.** [Custom ESP-NETIF interfaces](docs/api.md#custom-wi-fi-interfaces)
work with the station and SoftAP. [Independent ESP-NOW retries](docs/espnow.md#independent-retries)
let a ready peer use another peer's retry delay. The [station recorder](docs/api.md#station-incident-recorder)
can retain the events leading up to a failure.

**Relay testing.** The [single-client IPv4 relay](examples/ipv4_relay/)
passed LAN discovery and incoming TCP after two DHCP renewals.
[APSTA with IPv4 NAT](docs/softap.md#ipv4-routing-and-nat)
passed DNS and upstream pings before and after reconnecting. A separate
[HTTPS OTA test](docs/softap.md#relay-management-and-ota) verified both
rollback and a successful update. [Open hardware checks](TODO.md#-hardware-validation)
include plain routing with a static return route, four simultaneous
clients and airtime sharing under sustained load.

[Back to CedarMAC](README.md) · [Features](FEATURES.md) · [Benchmarks](BENCHMARKS.md)
