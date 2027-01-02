# CedarMAC for ESP32 roadmap

## Progress checklist

**23 of 29 numbered items are complete.** Five remain open and the
Arduino package (6) is deferred. All nine P2 items are complete.
See [results on ESP32 boards](TESTING.md). The [hardware checks](#-hardware-validation) and
[power measurements](#power-measurements-to-collect) below track additional
tests beyond the numbered items.

Check off each item after [verification](#verification-for-each-change).
Keep the numbers stable so discussions can refer to this list. See the
[ESP-IDF compatibility follow-ups](#esp-idf-compatibility-follow-ups),
[Wi-Fi Easy Connect (DPP) milestones](#wi-fi-easy-connect-milestones),
[power and connection milestones](#power-and-connection-milestones) and
[community wishes](#implementing-community-wishes) for detailed test plans.

### 🔴 P0 — Production readiness

- [x] **1.** [Flash-backed Wi-Fi configuration](docs/api.md#flash-storage) with opt-in NVS persistence, RAM selection and reset. [Two M5StickC Plus2 boards](docs/api.md#test-with-a-disposable-partition) passed five boots each. Separate software tests cover the same sequence.
- [ ] **2.** Resolve [HT20 burst loss with maximum modem sleep](docs/sleep.md#packet-loss-after-joining).
  Increasing the wait for TX queue space addressed one source of loss.
  The [paired test](docs/sleep.md#paired-ht20-burst-test) returned 720/720
  replies with sleep off and 720/720 with maximum sleep. The
  [Linux AP retest](docs/sleep.md#retest-with-wmm-and-dfs) returned
  2,400/2,400 in each mode despite 793 waits at maximum sleep. On
  [channels 1, 6 and 11](docs/sleep.md#matched-channel-tests) CedarMAC
  returned 14,400/14,400 on each AP with Bluetooth off. On
  [OpenWrt](docs/openwrt.md#buffering-during-maximum-sleep), groups of
  missing replies preceded 64 successful replies with no queue timeouts
  or ESP-NETIF drops. [Varying burst size](docs/openwrt.md#delivery-and-time-asleep)
  at a fixed rate reproduced this pattern for 172 of 173 losses with
  twelve requests per burst at ten beacons and Bluetooth off.
  A [single early wake retry](docs/openwrt.md#recovery-after-a-failed-wake)
  recovered all 3,600 replies in trials where the M5StickC Plus2
  deliberately withheld one wake frame.
  The [ordinary traffic retest](docs/openwrt.md#ordinary-traffic-after-the-change)
  still lost entire bursts at eight beacons. Check AP transmission
  failures against skipped receive positions separately from buffering.
  Check the power-save buffer and delivery timing on the original
  external AP. Record `wake_failed`, `tim_retries`, ESP-NETIF drops,
  TX queue waits, missed acknowledgments and skipped receive positions
  for each burst. Include `rx_nomem` for frames lost before
  ESP-NETIF. The [station recorder](docs/api.md#station-incident-recorder)
  can freeze on the first failure. The [core affinity results](docs/sleep.md#core-affinity)
  do not establish a scheduling cause.
- [x] **3.** Check [the Wi-Fi functions CedarMAC replaces](SECURITY.md).
  The [register](docs/cve-status.md) covers 15 CVE references across the MAC,
  driver key installation, ESP-NOW and SmartConfig. It separates
  [two-board radio tests](docs/cve-status.md#radio-tests) from host checks.
  [Five CedarMAC builds and two stock ESP-IDF builds](docs/cve-status.md#build-evidence)
  confirmed which libraries provide the functions.
- [x] **4.** Resolve or document the [ESP-IDF v6.1.1 differences in priority order](docs/idf-behavior.md#priorities).
  Recheck the [saved comparison](tests/idf_behavior/esp32.txt) after each change.
  - [x] [Measure both rate setters on hardware](docs/idf-behavior.md#transmit-rate-on-hardware), including a restart without setting a new rate.
  - [x] Repeat with the stock v6.2-beta1 peer. The full setter still returns `ESP_FAIL` before start.
  - [x] Verify [SoftAP startup events on hardware](docs/idf-behavior.md#board-check) with `--case ap-start-events` on five boots per driver.
  - [x] Offer an [AP default](docs/idf-behavior.md#initial-mode) for apps that omit mode selection. Still require an AP profile.
  - [x] Compare [reported bandwidth defaults and fallback](docs/idf-behavior.md#bandwidth-preference) across mode, protocol and country changes in the software API test.
  - [x] Match both bandwidth setters' errors on inactive interfaces.
  - [x] Keep home-channel event history across deinit and restore within one boot.
  - [x] Apply live rate-only changes to subsequent submissions and preserve pending completions.
  - [x] Reproduce the 20 MHz SoftAP startup and restart callbacks without changing the radio width.
- [x] **5.** [SoftAP reliability with two physical clients](docs/softap.md#two-client-test), both configured slots occupied, sleep delivery, group rekey and slot reuse.

### 🟠 P1 — Applications and compatibility

- [ ] **6.** **Deferred** — Package the [Arduino library and WiFiMulti integration](https://github.com/nuclearcat/cedarmac/issues/13).
  Test visible and hidden networks, one-pass discovery and reconnects.
- [ ] **7.** Resolve [Classic Bluetooth coexistence](docs/integration.md#classic-bluetooth).
  - [x] Keep the Linux L2CAP link active through Wi-Fi shutdown. Release
    the verified test connection before resetting the board.
  - [x] Check both startup orders and eight seconds of idle Wi-Fi with the
    [optional ESP-IDF scheduler](docs/integration.md#optional-classic-scheduler).
    Six boots with a separate Wi-Fi-only ESP32 AP returned
    [2,880/2,880 replies](docs/integration.md#classic-interoperability-results).
  - [x] Compare [sustained traffic on three channels](docs/sleep.md#matched-channel-tests)
    with the same station and two Wi-Fi-only APs. Include stock ESP-IDF
    with Classic and CedarMAC with Bluetooth off as controls.
  - [x] Compare [a wired sender and an OpenWrt AP](docs/openwrt.md)
    with both drivers at the same lwIP ARP queue length. Check Classic
    progress, reply latency and AP retries across sleep transitions.
  - [x] Run [Classic on both ESP32 boards](docs/integration.md#classic-on-both-esp32-boards)
    with the station and the AP each initiating L2CAP. Repeat with two
    stock images.
  - [ ] Resolve Wi-Fi join and traffic failures when both boards share
    their radios. Keep the L2CAP initiator fixed between comparisons.
    Require two Wi-Fi cycles, the idle check and the burst tests.
  - [x] Measure [loss by burst position](docs/openwrt.md#where-replies-went-missing-with-classic)
    with sleep off. In the matched controls, 57 of 2,800 first replies
    went missing with Classic and three without it.
  - [ ] Trace how traffic builds up with Classic and sleep off.
    Correlate AP submission times with station delivery bursts, receive
    allocation failures and TX queue timeouts. Track lost receive positions at
    maximum sleep separately. Check Block ACKs in both directions.
- [x] **8.** [Deep sleep with fast reconnection](docs/sleep.md#timer-sleep-and-reconnection) and a fallback scan after channel changes.
- [x] **9.** [Manual light sleep with station restart](docs/sleep.md#timer-sleep-and-reconnection) on wake.
- [ ] **10.** Add WPA2/WPA3-Enterprise station authentication with 802.1X/EAP.
  The proposed first method is EAP-TLS with client certificates and checks
  on the server name, trust chain and certificate dates. Test WPA2-Enterprise
  and WPA3-Enterprise 128-bit separately, including DHCP, traffic and reconnects.
  Enterprise authentication is currently unavailable.
- [x] **11.** [Enhanced Open](docs/api.md#enhanced-open) with Opportunistic Wireless Encryption (OWE). Both roles verified against ESP-IDF with group 19 and required PMF.
- [x] **12.** [Configurable SoftAP beacon interval, DTIM period and group rekey interval](docs/softap.md#ap-timing).
- [x] **13.** [Station connection retry count and security-based AP selection](docs/scan.md#candidate-retries).

### 🟡 P2 — MAC, power saving and roaming

- [x] **14.** [Multiple simultaneous Block ACK agreements](docs/ht.md#two-receive-agreements). Three station TX and two RX agreements verified together on hardware.
- [x] **15.** [A-MPDU receive windows of 8, 16 or 32 frames](docs/ht.md#receive-window-size).
- [x] **16.** [Paired A-MSDU transmission](docs/ht.md#transmit-a-msdus) on the station.
- [x] **17.** [Separate WMM queues and station priorities](docs/ht.md#station-priorities) for voice, video, best effort and background traffic.
- [x] **18.** [WMM unscheduled automatic power save delivery (U-APSD)](docs/sleep.md#u-apsd) with all or selected access categories and legacy fallback.
- [x] **19.** [SoftAP HT40](docs/softap.md#ht40) with [RX](docs/softap.md#receiving-a-mpdus) and [TX](docs/softap.md#sending-a-mpdus) A-MPDUs verified together on two ESP32s.
- [x] **20.** [WPA3 fast roaming with FT-SAE](docs/scan.md#ft-sae). Protected handoffs verified on two ESP32s with one DHCP lease.
- [x] **21.** [802.11k link and serving-beacon measurements](docs/scan.md#80211k-measurements) and [2.4 GHz MBO](docs/api.md#multi-band-operation). Tested with CedarMAC and ESP-IDF stations.
- [x] **22.** [802.11 fragmentation and reassembly](docs/ht.md#fragmentation-and-reassembly) for unicast infrastructure traffic. Both directions verified on two ESP32s.

### 🟢 P3 — Bridges, ad-hoc networking and proposals

- [ ] **23.** Validate the [four-address Ethernet bridge (WDS)](docs/wds.md#volunteer-hardware-check)
  on an ESP32 with Ethernet, a compatible AP and two wired clients.
  [Two boards](docs/wds.md#two-board-radio-test) passed WPA2 radio tests with
  three separate leases. Repeat with a physical switch and wired devices.
- [x] **24.** [Optional APSTA IPv4 routing and NAT](docs/softap.md#ipv4-routing-and-nat) through lwIP. A stock ESP32 client passed DHCP, DNS and upstream gateway checks through NAT before and after reconnect.
- [ ] **25.** Verify [IBSS interoperability with Linux](docs/ibss.md#volunteer-hardware-check).
  [Two ESP32s](docs/ibss.md#two-esp32-boards) passed both startup orders
  and all 20 pings. The tested Linux ath12k adapter did not advertise IBSS.
  In the [OpenWrt test](docs/openwrt.md#test-setup), the rt2800_wmac AP
  and the laptop's iwlwifi station both advertised IBSS. Neither listed
  IBSS alongside its active role in `iw phy`. Use a spare
  2.4 GHz radio and check beacon timing, acknowledgments, bidirectional
  pings and peer expiry with each side creating the network.
- [x] **26.** [Two virtual SoftAP SSIDs](docs/softap.md#two-virtual-softap-networks)
  on one 20 MHz channel. Separate BSSIDs, DHCP networks, key renewal
  and simultaneous clients verified on the original ESP32. Both receiver
  filters are occupied, so a simultaneous upstream station is unavailable.
- [x] **27.** [Per-client downlink limits and airtime scheduling](docs/softap.md#per-client-downlink-limits-and-airtime). Saturated sharing verified on the host, limits on hardware.
- [x] **28.** [Optional multicast-to-unicast conversion](docs/softap.md#multicast-to-unicast). IPv4 delivery verified on hardware, IPv6 and relaying on the host.
- [x] **29.** [Optional station protocols](docs/integration.md#station-protocol-costs) with flash, DRAM, IRAM, heap and throughput measured on two ESP32s.

### Feasibility studies

These features are currently unsupported. The reviews will help us decide
which ones to add to the numbered roadmap.

- [ ] **ESP-MESH** — Assess interoperability with ESP-IDF mesh nodes.
- [ ] **WAPI** — Assess the authentication and encryption support required on the original ESP32.

### ⚡ [Power saving](#power-management)

- [x] Continuous reception
- [x] Minimum modem sleep
- [x] Maximum modem sleep
- [x] Configurable listen interval
- [x] Runtime switching between sleep policies
- [x] Sleep between unsuccessful scans with bounded reconnect backoff
- [x] Dynamic frequency scaling (DFS)
- [x] [Automatic light sleep while connected](docs/sleep.md#automatic-light-sleep)
- [x] [Scheduled ESP-NOW wake windows](docs/espnow.md#scheduled-receive-windows)

### 🔐 [Security](#station-security)

- [x] Open networks and [Enhanced Open](docs/api.md#enhanced-open) with OWE
- [x] WPA-Personal and WPA2-Personal with CCMP/AES
- [x] Pairwise and group keys, group key renewal and replay checks
- [x] [Optional and required Protected Management Frames (PMF, 802.11w)](docs/api.md#protected-management-frames)
- [x] [WPA3-Personal with SAE](docs/api.md#wpa3-personal)
- [x] [SAE PMKSA caching across reconnects](docs/api.md#sae-session-caching)

### 📡 [Scanning and connections](#connection-management)

- [x] Passive scanning, channel selection and fallback
- [x] Active scanning and directed probes for hidden SSIDs
- [x] Automatic reconnect, DHCP and gateway ping
- [x] [Application scan API with results and completion events](docs/api.md#scans-and-joining)
- [x] [Strongest compatible AP selection by RSSI](docs/scan.md#signal-selection)
- [x] [Multiple saved networks](docs/scan.md#saved-networks)
- [x] Runtime SSID and credential changes in RAM
- [x] Runtime connect and disconnect
- [x] [Clean driver shutdown and restart](docs/api.md#hardware-results)
- [x] [Channel Switch Announcements (CSA)](docs/scan.md#channel-switches)
- [x] [Roaming between APs](docs/scan.md#roaming)
- [x] [802.11k neighbor reports](docs/scan.md#80211k-neighbor-reports)
- [x] [802.11k link and serving-beacon measurements](docs/scan.md#80211k-measurements)
- [x] [MBO admission and channel preferences on 2.4 GHz](docs/api.md#multi-band-operation)
- [x] [802.11v BSS transition management](docs/scan.md#80211v-bss-transitions)
- [x] [802.11r fast BSS transitions](docs/scan.md#80211r-fast-bss-transitions)

### 📶 [MAC and 802.11n features](#mac-and-80211n)

- [x] 802.11b/g/n with HT20, optional HT40 and short guard intervals
- [x] Automatic rate adaptation and legacy fallback
- [x] A-MSDU reception and validation
- [x] Optional A-MSDU transmission for two queued packets
- [x] A-MPDU reception with a configurable reorder window
- [x] Optional per-TID A-MPDU transmission with selective retries
- [x] Up to eight queued frames per A-MPDU within the negotiated window
- [x] [U-APSD with legacy fallback](docs/sleep.md#u-apsd)
- [x] [Unicast fragmentation and reassembly](docs/ht.md#fragmentation-and-reassembly)

### 🧩 [Modes and APIs](#operating-modes-and-apis)

- [x] Station mode with ESP-NETIF and lwIP
- [x] [Custom ESP-NETIF station and SoftAP interfaces](docs/api.md#custom-wi-fi-interfaces) with manual and automatic lifecycle handling
- [x] [Station incident recorder](docs/api.md#station-incident-recorder) with selectable triggers, counters and a bounded RAM history
- [x] Standalone SoftAP with WPA2, DHCP and an optional HTTP test page
- [x] SoftAP per-client rate selection
- [x] [Station WMM queues and traffic priorities](docs/ht.md#station-priorities)
- [x] SoftAP WMM
- [x] SoftAP HT20 and optional HT40
- [x] Simultaneous SoftAP and station mode
- [x] Monitor mode and a promiscuous receive API
- [x] [ESP-NOW peers, broadcast and CCMP](docs/espnow.md)
- [x] [ESP-NOW temporary channels and switch-channel TX](docs/espnow.md#temporary-channels)
- [x] [Channel State Information (CSI) reporting](docs/csi.md)
- [x] [ESP-IDF `esp_wifi_*` compatibility layer](docs/api.md) for station, SoftAP, APSTA and null mode
- [x] [SmartConfig](docs/smartconfig.md) with ESPTouch v1, v2, reserved data and optional mode 2 encryption. Encrypted v2 passed on two M5StickCs with a [Linux sender](docs/smartconfig.md#send-from-linux).
- [x] [AirKiss and automatic ESPTouch v1/AirKiss selection](docs/smartconfig.md#software-tests). Software tests cover both selections using packet sizes from Tencent Cloud and Espressif senders. [Phone tests pending](#-hardware-validation).
- [x] [Country settings and 802.11d](docs/api.md#country-settings)
- [x] [Transmit power control](docs/api.md#transmit-power)
- [x] [Dynamic carrier sense](docs/api.md#dynamic-carrier-sense)
- [x] [Raw 802.11 transmission, rates and completion callback](docs/api.md#raw-80211-transmission)
- [x] [Remain on channel and action frame requests](docs/api.md#off-channel-requests)
- [x] [All 89 baseline `esp_wifi.h` functions](docs/api.md#api-inventory), including FTM compatibility calls

### 🧪 Hardware validation

- [x] Verify [protected traffic on two ESP32 boards](docs/cve-status.md#radio-tests),
  including key renewal, roaming, fragmentation, aggregation and every
  supported ESP-NOW v2 payload length. See the [verification limits](docs/cve-status.md#more-evidence-needed).
- [ ] Report to Espressif that ESP-IDF's station gets stuck after a short AP
  outage, without `WIFI_EVENT_STA_DISCONNECTED`. With ESP-IDF on both
  boards, an ESP32 station got stuck in all 12 outages of 5.0 to 8.1 seconds
  and recovered in all 6 of 8.6 to 10.1 seconds (v6.1.1 and v6.1-829). An
  ESP32-S2 station got stuck in the only one tried, 1.4 seconds. First
  test 1 to 5 seconds, ESP-IDF `master` and with PMF off, using the
  ESP32 as the AP because the S2's USB console restarts disturb the timing.
- [ ] Find why TCP is slower than with ESP-IDF's driver in AP+STA mode with
  ESP-NOW active. In the [ESP32-S2 comparison](docs/esp32s2.md#hardware-results)
  the board sent 1.0 to 1.1 Mbps against 1.4 to 1.5, and received 1.0 to 1.8
  against 2.1 to 2.2. Station-only TCP matches ESP-IDF on both chips. Repeat
  without ESP-NOW and with one direction at a time to separate the causes.
- [ ] Reproduce the intermittent [OpenWrt join failures](docs/openwrt.md#test-setup)
  with Bluetooth off. Record the connection phase and disconnect reason
  on cold starts with each driver. Count failures before DHCP separately
  from losses during traffic.
- [ ] Compare [weak-signal station links](#weak-signal-station-links) on
  a normal 2.4 GHz router with ESP-IDF, CedarMAC and both PHYs.
- [ ] Investigate [unconfirmed short frames](docs/idf-behavior.md#short-frame-confirmations) on one M5StickC.
  - [x] Run `--case confirmations --report FILE` on channels 1, 6 and 11.
    Count peer receipt, duplicate copies and TX confirmations separately
    by frame length and direction. Record noise floor and callback time.
  - [x] Swap the two firmware images and check both directions on all three channels.
  - [x] Alternate the driver on one sender with the same stock receiver,
    positions and rates. Run `--case confirmations-idf` for the control.
  - [ ] Measure channel occupancy during each run with an independent
    instrument. Repeat on a second pair of boards.
  - [ ] If short frames still stand out under light load, check ACK timing,
    receive recovery and automatic gain control on the sender.
- [x] [Encrypted ESPTouch v2 from Linux](docs/smartconfig.md#laptop-and-two-esp32-boards) on a disposable WPA2 network. Check profile delivery, association, DHCP and receipt of the UDP acknowledgment on the laptop.
- [ ] [SmartConfig](docs/smartconfig.md#verification) with a real phone and ESP32. Check AirKiss, ESPTouch v1, both combined-mode senders and encrypted v2 on a disposable WPA2 network. Verify DHCP, phone confirmation, cancellation, retry and APSTA on the AP’s channel.
- [x] [NVS restart and reset](docs/api.md#test-with-a-disposable-partition) on two M5StickC Plus2 boards, with full and station-only firmware.
- [x] Filled both SoftAP slots in a two-slot key split, including a sleeping client and group rekey (item 5).
- [ ] Repeat the [two-slot test](docs/softap.md#two-client-test) with four
  simultaneous physical clients at the default split and with larger key splits.
- [ ] Verify legacy and HT20 clients together and measure beacon timing under mixed traffic.
- [ ] Test attached monitoring with multiple AP clients. Compare long A-MPDUs and control traffic with an independent receiver.
- [ ] Check [airtime sharing](docs/softap.md#paired-downlink-tests) with two saturated physical clients (item 27).
- [ ] Repeat [multicast forwarding](docs/softap.md#two-client-test) with two physical clients and a reliable peer (item 28). The Linux forwarding run stalled during discovery or DHCP.
- [ ] Validate TKIP on the ESP32
- [x] Test discovery, reconnect and modem sleep with a physical hidden AP
- [ ] Test simultaneous encrypted ESP-NOW peers.
- [x] Verified [SoftAP isolation](docs/softap.md#two-client-test) and opt-in forwarding with two physical clients.
- [x] Verify [APSTA NAT](docs/softap.md#ipv4-routing-and-nat) with a physical client, including DNS, return traffic and an upstream reconnect.
- [x] Verify the [single-client IPv4 relay](examples/ipv4_relay/) on two ESP32s with separate LAN leases, DHCP renewal, inbound TCP and optional UDP broadcast discovery.
- [ ] Test plain IPv4 routing without NAT on hardware with a static return route on the upstream router.
- [ ] Verify [HT40 and STBC CSI](docs/csi.md) on hardware. Compare
  subcarrier order and scaling with an independent receiver. Current live
  checks cover legacy OFDM and HT20.
- [ ] Repeat [ESP-NOW recovery](docs/espnow.md#recovering-a-coordinator) when a gateway rejoins an AP on another channel.
- [ ] Measure broadcast and multicast loss when maximum modem sleep skips DTIMs

### 🔋 [Deferred power measurements](#power-measurements-to-collect)

- [ ] Compare AXP192 USB input readings with the ESP-IDF reference
- [ ] Measure battery discharge with the AXP192 coulomb counters
- [ ] Measure board current with an external meter
- [ ] Compare idle current, wake latency, packet loss and reconnection energy by mode

---

## ESP-IDF compatibility follow-ups

The [v6.1.1 comparison](docs/idf-compatibility.md) has 145 functions that
link only on stock, including six DPP functions. Item 4 covers the
[runtime comparison](docs/idf-behavior.md#results). Track the wider
application checks separately.

- [x] Add [`esp_wifi_ap_get_sta_list_with_ip()`](docs/idf-compatibility.md#softap-client-addresses)
  for `WIFI_AP_DEF`. Compare DHCP precedence, ARP fallback and unknown
  addresses with ESP-IDF in the software test. Check second-AP isolation.
- [x] Verify the default AP client IPv4 lookup against the DHCP event
  on [two M5StickCs](docs/idf-compatibility.md#softap-client-addresses)
  with one associated station.
- [ ] Use a static-IP client to check ARP fallback on an ESP32 AP and
  repeat the DHCP and ARP checks with two SSIDs.
- [x] [Compare stock Wi-Fi settings](tools/check_wifi_config.py) with a
  configured CedarMAC build. Report ignored booleans and mismatches in
  both directions without logging application strings.
- [x] Run software startup tests on [both SDK roaming examples](tests/idf_compat/roaming.py) with
  unmodified defaults, compare startup with stock and reproduce the
  original rejection with MBO off. Preserve RAM storage when copying a
  stock configuration with NVS enabled.
- [x] Boot the [SDK SmartConfig example in software](docs/smartconfig.md#software-tests)
  to the scan event on both drivers with CedarMAC SmartConfig enabled.
- [x] Check [stock NVS profiles](docs/idf-compatibility.md#stored-profiles)
  with CedarMAC persistence off and on. Verify that the original stock
  SSID and password records keep their contents.
- [x] Supplement the [baseline archive check](tests/idf_api_check.py)
  with [stock and CedarMAC links](tests/idf_compat/run.py) across 18
  headers. Check the final ELF and distinguish missing declarations from
  missing definitions in the [301-function inventory](tests/idf_compat/esp32.csv).
- [x] Expose [SmartConfig ACK start and stop](docs/smartconfig.md#controlling-replies).
  Check cancellation, restart and repeated starts in the same session.
- [x] Implement the seven [Wi-Fi interface helpers](docs/api.md#low-level-wi-fi-drivers).
  Compare STA and AP handles, callback registration and IPv6 neighbors
  with stock. Verify a DHCP lease through a custom receive callback.
- [x] Identify [users of the low-level helpers](docs/idf-compatibility.md#interface-and-supplicant-helpers)
  in ESP-IDF. Four supplicant functions still link only on stock.
- [ ] Compare the remaining supplicant functions with stock, including
  MAC parsing and PMK cache controls, before exposing them to applications.
- [x] Check [23 configuration cases](docs/idf-compatibility.md#configuration-checks)
  in [four builds](tests/idf_profiles/run.py). Compare each return code
  and the fields read back after successful profile changes.
- [x] Check the [two conditional Wi-Fi calls](docs/idf-compatibility.md#conditional-wi-fi-calls)
  in the expanded link test. Record stock return codes and verify which
  [power-save example](tests/idf_compat/power_save.py) retains resampling.
- [ ] Implement coexistence power control and measure its effect with
  Classic Bluetooth and Wi-Fi active. Compare both settings against stock.
- [ ] Implement beacon sampling, the unstable-offset event and resampling.
  Check event thresholds and sleep timing on hardware with controlled
  beacon loss before advertising the SDK options.
- [x] Support [fast-scan retries](docs/scan.md#candidate-retries). Preserve
  the count in NVS and [compare failed joins](docs/idf-behavior.md#connection-retries)
  with ESP-IDF in both scan modes.
- [ ] Run the [fast-scan retry test on two boards](docs/scan.md#fast-scan-retries-on-two-boards).
  Record authentication starts, disconnect reasons and elapsed times
  with both drivers as the station. Check DHCP and pings on success.
- [ ] Address SAE options, Transition Disable and AP BSS Max Idle
  separately. Keep the [profile expectations](tests/idf_profiles/esp32.csv)
  aligned with each verified change.
- [ ] Assess the WPS station enrollee and SoftAP registrar separately
  using both stock examples. Keep [Enterprise under item 10](#-p1--applications-and-compatibility)
  and [DPP under its own milestones](#wi-fi-easy-connect-milestones).
- [ ] Assess Wi-Fi Aware synchronized discovery and experimental
  unsynchronized discovery separately from the [ESP-MESH study](#feasibility-studies).

## Wi-Fi Easy Connect milestones

Support both Device Provisioning Protocol (DPP) roles on the original
ESP32 in one firmware, with one active session at a time. Keep the ESP-IDF
v6.1.1 API for the **enrollee** that receives credentials. Give the optional
**configurator** a separate CedarMAC API to provision other devices.
The [initial checks](docs/idf-compatibility.md#wi-fi-easy-connect)
covered stock enrollee startup and both roles in the upstream host library.
CedarMAC still lacks all six ESP-IDF DPP entry points.

- [ ] **DPP-1. Record the ESP-IDF reference.** Add a repeatable
  [behavior test](tests/idf_behavior) for all six `esp_supp_dpp_*` functions
  in [`esp_dpp.h`](https://github.com/espressif/esp-idf/blob/v6.1.1/components/wpa_supplicant/esp_supplicant/include/esp_dpp.h).
  Save stock return codes and event order for initialization, QR bootstrap,
  listening, cancellation and restart. Track these functions separately
  from the [89 `esp_wifi.h` functions](tests/idf_api_check.py).
- [ ] **DPP-2. Build the shared protocol engine.** Use the pinned hostap
  sources with ESP32 crypto and OS adapters. Honor `CONFIG_ESP_WIFI_DPP_SUPPORT`
  (off by default) and `CONFIG_ESP_WIFI_DPP_MAX_CONF_OBJ` (1–10, default 3).
  Test both QR roles in memory. Build with DPP on and off, compare flash
  and heap use and pass the [link check](cmake/verify_wifi.cmake) without
  stock Wi-Fi MAC or supplicant archives.
- [ ] **DPP-3. Run the [ESP-IDF enrollee example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/wifi_easy_connect/dpp-enrollee) unchanged.**
  Match the DPP-1 software reference before testing over the air.
  Initialization must succeed in STA and
  APSTA and return `ESP_ERR_DPP_FAILURE` in AP-only mode or on a second
  initialization. Check `WIFI_EVENT_DPP_URI_READY` and reject listening
  before Wi-Fi starts with `ESP_ERR_INVALID_STATE`. Verify [action frames
  and channel requests](docs/api.md#off-channel-requests), timeout reporting
  through `WIFI_EVENT_DPP_FAILED` and a successful retry.
- [ ] **DPP-4. Join WPA2 and WPA3 networks as an enrollee.** Receive
  PSK and SAE profiles separately and together. Check `WIFI_EVENT_DPP_CFG_RECVD`
  for the first profile in `wifi_cfg`, the correct `total_conf` and ordered
  `configs[]` up to the configured limit. Let the application choose a
  fallback profile. Verify DHCP, gateway replies and reconnect on hardware.
- [ ] **DPP-5. Provision a peer as a configurator.** Add an opt-in
  `cedarmac_dpp_*` API. Initiate enrollment from a stock ESP32's QR URI
  and respond when a compatible phone scans CedarMAC's QR code. Verify
  the selected SSID and authentication mode on each peer. Cancel, retry
  and switch roles without rebooting or logging credentials.
- [ ] **DPP-6. Provision a phone for the second SoftAP SSID.** Run
  [two virtual SoftAPs](docs/softap.md#two-virtual-softap-networks) on
  their shared channel in AP-only mode. With the phone on the first SSID,
  offer credentials for the second. Let the user approve the join. Verify
  the new DHCP subnet and gateway, continued traffic for another client
  on the first SSID and isolation between networks. Decline the offer in
  a separate run and confirm the phone stays on the first SSID.
- [ ] **DPP-7. Verify native DPP authentication.** Install and clear
  connector credentials with `esp_supp_dpp_set_config()`. Complete Network
  Introduction and join a `WIFI_AUTH_DPP` network without a password.
  Check reconnect, rejection of an invalid connector and fallback to a
  personal network after clearing the connector. Compare with stock ESP-IDF
  against the same AP.

## Power and connection milestones

CedarMAC supports a station, a standalone [SoftAP](docs/softap.md)
and [both roles on one channel](docs/softap.md#simultaneous-station-and-ap).
The station supports continuous reception, minimum and maximum modem
sleep, sleep between scans, dynamic frequency scaling (DFS),
automatic light sleep while connected and scheduled ESP-NOW reception.
The [timer sleep example](docs/sleep.md#timer-sleep-and-reconnection)
restarts a station after manual light sleep and uses a channel hint
after deep sleep.

This roadmap covers the original ESP32, including the ESP32-PICO-D4.
The reference driver is Espressif's Wi-Fi stack in ESP-IDF v6.1.1.

Effort estimates are relative. Keep changes small enough to test and
commit independently. Compare each new power mode with the reference
driver on the same board before tuning it.

| Milestone | Feature | Effort | How to verify it |
| --- | --- | --- | --- |
| 1 | [Maximum modem sleep and configurable listen interval](docs/sleep.md#hardware-comparison) (done) | Low | Verified association fields on the host and wake times above and below the DTIM period on the board. |
| 2 | [Disconnected-state sleep and reconnect backoff](docs/sleep.md#disconnected-hardware-comparison) (done) | Low | Measured PHY-off intervals on an M5StickC. The test firmware filtered incoming frames to trigger link loss, then rejoined the AP over WPA2, obtained a DHCP lease and received gateway replies. |
| 3 | [Dynamic frequency scaling (DFS)](docs/sleep.md#dynamic-frequency-scaling) (done) | Medium | Checked CPU clocks, radio lock activity and buffered traffic on the board. Tested key renewal with an in-memory peer. |
| 4 | [Automatic light sleep while associated](docs/sleep.md#automatic-light-sleep) (done) | High | Verified CPU sleep entries, wake locks and buffered traffic with both modem sleep policies on one association. |
| 5 | [Clean driver shutdown and restart](docs/api.md#hardware-results) (done) | Medium | Repeated connect, stop and restart on hardware. A separate 12-cycle test checked scan cancellation, ADC2 ownership, task counts and heap integrity. |
| 6 | Manual light sleep with station restart (done) | Medium | Both station drivers stopped and restarted twice on timer wake, rejoined and verified DHCP and pings. |
| 7 | Deep sleep and fast reconnection (done) | Medium | Both drivers rejoined on four timer resets, including two changes of AP channel. |
| 8 | AP selection (done) | Medium | [Directed discovery and RSSI selection](docs/scan.md) tested with a hidden AP. Host tests compare several APs sharing an SSID. |
| 9 | [Protected management frames](docs/api.md#protected-management-frames) (done) | High | Both boards joined with PMF required, exchanged 40 pings and disconnected. Host tests cover integrity, replay handling, SA Query and fast transitions. |
| 10 | [WPA3-Personal with SAE](docs/api.md#wpa3-personal) (done) | High | Both roles joined WPA3-only and mixed networks with PMF and DHCP. A separate mixed AP returned 20 gateway pings over two WPA3 connections. Host tests reject invalid credentials. |
| 11 | [Standalone SoftAP](docs/softap.md) (done) | High | A phone joined with WPA2, acquired a DHCP lease and fetched the local page before and after reconnecting. |

### README follow-up

- [ ] Update the [invitation to Espressif](README.md#why-cedarmac) with a
  verified example of a community request. Explain how source access can
  help more teams choose ESP32. Offer to maintain CedarMAC extensions and
  share interoperability tests. Invite collaboration on documentation,
  development hardware and sponsorship.

## Weak-signal station links

In the [OpenWrt burst trials](docs/openwrt-ht20.csv) with sleep and
Bluetooth off, both drivers returned over 99.9% of requests. The AP
recorded 10.6 retries per 100 TX packets with ESP-IDF and 23.3 with
CedarMAC. Signal levels were strong, and the [runs](docs/openwrt.md#test-setup)
differed in timing and receive Block ACK windows. Weak-signal performance
remains unmeasured.

- [ ] **Establish a baseline.** Alternate ESP-IDF v6.1.1 and CedarMAC
  on the same ESP32 with the Espressif PHY, a fixed router and a wired
  peer. Use HT20, WMM and matched Block ACK windows. Start with Bluetooth,
  power save and dynamic carrier sense off. Repeat at fixed positions or
  attenuation steps from a strong link through the first failures.
  Count failed joins, DHCP failures and disconnects across all boots.
  Measure delivery in each direction, consecutive losses, p95 latency,
  AP retries and [station counters](docs/api.md#live-link-quality).
- [ ] **Step down sooner on upload retries.** Test lowering the starting
  MCS one step when the first eight originals in a
  [rate control](components/cedarmac/tx_control.c) window all succeed
  only after retries. In a 128-frame host replay where only MCS0 and
  legacy rates up to 6 Mbps worked, retries fell from 160 to 56.
  Check the extra airtime seen during brief fades and on 1 Mbps-only
  links. Test legacy station rate adaptation separately.
- [ ] **Check the retry chain.** With 12 or 24 Mbps as the lowest basic
  rate, test one long-guard HT20 MCS0 retry when negotiated. Keep the
  retry limit and final basic rate. Compare with routers allowing 1 or
  6 Mbps. Check single frames and missed Block ACKs separately.
- [ ] **Confirm the AP is gone before leaving an idle link.** Compare
  [station timeout handling](components/cedarmac/station.c) with
  [ESP-IDF's five probes](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/station-scenarios.html#wi-fi-beacon-timeout).
  Test bounded probes on the home channel only after inactivity. Check
  the associated BSSID and preserve explicit disconnects and channel
  changes. Compare six- and ten-second timers during short fades and
  measure detection delay when the AP actually disappears.
- [ ] **Isolate CedarPHY.** Hold each MAC fixed and swap only the PHY.
  Compare fresh boots with dynamic carrier sense off, enabling then
  disabling it, and retuning. Check whether a `-99` reset reapplies
  thresholds after a noise floor update differently from `0`. Measure
  packet error rate at known input levels, TX power, EVM and spectral
  mask on a controlled bench before claiming a sensitivity gain.

The separate `esp32-weak-signal` lab has six builds and a procedure in
`LAB.md`. The `early` and `mcs0` prototypes passed host checks. Keep
each change opt-in until repeated board tests show better delivery or
lower airtime without delaying recovery or hurting strong links.

## Implementing community wishes

The indented checkboxes record completed and pending ESP32 hardware
tests. Each implemented feature also has host tests and an ESP32 build.
Optional behavior stays off by default. The ESP-NOW peer table still
defaults to 20 entries.

To help verify a feature, open its CedarMAC issue and report your board
model, ESP-IDF version, enabled options and results. Leave out network
names, device addresses, credentials and full logs. The issues link to
the original requests and credit the people who raised them.

- [x] **[ESP-NOW retry limits and packet deadlines](docs/espnow.md#retry-limits-and-packet-deadlines).**
  Peer and packet overrides include zero retries. Deadlines include queue time.
  [CedarMAC #1](https://github.com/nuclearcat/cedarmac/issues/1) ·
  [ESP-IDF #9383](https://github.com/espressif/esp-idf/issues/9383)
  - [x] [Two M5StickCs](docs/espnow.md#retry-capacity-and-recovery-test)
    verified live delivery, offline retries, queued expiry and one final
    report per accepted unicast in six consecutive runs.
  - [x] [Independent retries](docs/espnow.md#independent-retries) let a live
    destination use another peer's retry waits. The gateway received all
    five 30 ms updates. With the default FIFO all three expired in the queue.

- [x] **[Configurable ESP-NOW peer capacity](docs/espnow.md#peer-capacity).**
  Choose 1–256 entries independently of hardware keys. The guide lists
  static RAM and queue costs.
  [CedarMAC #2](https://github.com/nuclearcat/cedarmac/issues/2) ·
  [esp32-wifi-lib #23](https://github.com/espressif/esp32-wifi-lib/issues/23)
  - [x] Verified encrypted delivery through the 33rd entry and after
    removing and reusing it with fresh keys. Only one peer is active.

- [x] **[ESP-NOW channel recovery](docs/espnow.md#recovering-a-coordinator).**
  A standalone sensor checks its home channel first and changes channel
  only after a fresh encrypted reply from its configured gateway.
  [CedarMAC #3](https://github.com/nuclearcat/cedarmac/issues/3) ·
  [ESP-IDF #18997](https://github.com/espressif/esp-idf/issues/18997) ·
  [ESP-IDF #18661](https://github.com/espressif/esp-idf/issues/18661)
  - [x] Two boards verified cancellation, an offline gateway and recovery
    after a gateway returned from channel 1 to 11 while its sensor slept.
  - [ ] Repeat with a gateway that rejoins an AP on a different channel.

- [x] **[Per-peer delivery counters](docs/api.md#per-peer-delivery-counters).**
  ESP-NOW and SoftAP snapshots can be enabled independently.
  [CedarMAC #4](https://github.com/nuclearcat/cedarmac/issues/4) ·
  [ESP-IDF #19269](https://github.com/espressif/esp-idf/issues/19269) ·
  [ESP-IDF #18882](https://github.com/espressif/esp-idf/issues/18882)
  - [x] ESP-NOW counts matched callbacks for live, offline and expired sends.
  - [x] Verified [SoftAP buffering, TIM indications and ACKs](docs/api.md#hardware-results)
    before and after a sleeping ESP-IDF station reconnected.
  - [ ] Verify poll and release counts with a client that sends PS-Poll.

- [x] **[SoftAP client isolation](docs/softap.md#client-isolation).**
  Clients stay isolated by default. Trusted networks can opt into forwarding.
  [CedarMAC #5](https://github.com/nuclearcat/cedarmac/issues/5) ·
  [ESP-IDF #13781](https://github.com/espressif/esp-idf/issues/13781) ·
  [ESP-IDF #19427](https://github.com/espressif/esp-idf/issues/19427) ·
  [ESP-IDF #19584](https://github.com/espressif/esp-idf/issues/19584)
  - [x] [Two physical clients](docs/softap.md#two-client-test) verified AP
    reachability, isolation and opt-in unicast forwarding across reconnects.
  - [ ] Verify client-to-client ARP and multicast forwarding on hardware
    before and after reconnecting. Multicast forwarding has host coverage.
  - [x] [OpenWrt and a stock ESP32](docs/softap.md#use-an-openwrt-ap-as-the-second-client)
    verified ten consecutive joins on each SSID with the other network active.
  - [ ] Repeat [broadcast delivery on OpenWrt](docs/softap.md#openwrt-and-the-stock-esp32)
    on a quiet channel. The shared channel showed losses with both one
    and two SSIDs.

- [x] **[Shared SoftAP and ESP-NOW key slots](docs/api.md#sharing-pairwise-keys).**
  All eleven partitions of the ten pairwise slots have host coverage,
  including cleanup and refusal of live changes.
  [CedarMAC #6](https://github.com/nuclearcat/cedarmac/issues/6) ·
  [ESP-IDF #11697](https://github.com/espressif/esp-idf/issues/11697)
  - [x] [Two M5StickCs](docs/api.md#hardware-results) verified protected
    Wi-Fi traffic and encrypted echoes with six, ten and nine ESP-NOW
    entries, including a slot transferred from SoftAP to ESP-NOW and back.

- [x] **[Four-address station and SoftAP](docs/wds.md).**
  Two ESP32s exchanged traffic over WPA2 using one station address and
  two downstream lwIP addresses before and after a station reboot.
  Host tests also cover full-size frames, isolation and key renewal.
  [CedarMAC #7](https://github.com/nuclearcat/cedarmac/issues/7) ·
  [esp-iot-bridge #16](https://github.com/espressif/esp-iot-bridge/issues/16) ·
  [ESP-IDF #16094](https://github.com/espressif/esp-idf/issues/16094)
  - [ ] Follow the [two-client procedure](docs/wds.md#volunteer-hardware-check)
    to verify DHCP and gateway traffic with a physical Ethernet adapter.

- [x] **[Open ad-hoc networking prototype (IBSS)](docs/ibss.md).**
  Two ESP32 boards exchanged traffic directly. Separate host tests
  check ARP, beacon timing and peer expiry with two lwIP interfaces.
  [CedarMAC #8](https://github.com/nuclearcat/cedarmac/issues/8) ·
  [ESP-IDF #989](https://github.com/espressif/esp-idf/issues/989)
  - [x] [Two M5StickCs](docs/ibss.md#two-esp32-boards) passed both
    startup orders, 20 pings, beacon exchange, ACKs and peer expiry.
  - [ ] Follow the [Linux peer procedure](docs/ibss.md#volunteer-hardware-check)
    to verify timing, ACKs and bidirectional pings in both startup orders.

- [x] **[Live link quality](docs/api.md#live-link-quality).** Read the
  last acknowledged TX and accepted RX rates, retries, failed transmissions,
  signal and background noise for the station and individual AP clients.
  [CedarMAC #9](https://github.com/nuclearcat/cedarmac/issues/9) ·
  [ESP-IDF #16135](https://github.com/espressif/esp-idf/issues/16135) ·
  [ESP-IDF #5586](https://github.com/espressif/esp-idf/issues/5586)
  - [x] Verify rates, noise and fresh counters after reconnect in both
    roles with `--case quality` on two M5StickCs.

- [x] **[Multi-SSID scans](docs/api.md#multi-ssid-scans).** Search up to
  four names in one channel pass. The [standalone station](docs/scan.md#saved-networks)
  can share the pass across saved profiles while preserving priority.
  [CedarMAC #10](https://github.com/nuclearcat/cedarmac/issues/10) ·
  [ESP-IDF #15558](https://github.com/espressif/esp-idf/issues/15558)
  - [x] Run the paired `--case multi-scan` check with the hidden AP last.

- [x] **[Connect from a recent scan](docs/api.md#connect-from-a-scan-result).**
  Select a BSSID and maximum age, then start normal authentication
  without another discovery pass. Keep ordinary scans available as fallback.
  [CedarMAC #11](https://github.com/nuclearcat/cedarmac/issues/11) ·
  [ESP-IDF #9103](https://github.com/espressif/esp-idf/issues/9103)
  - [x] Run the paired `--case scan-connect` check for direct WPA2 connection
    to the selected hidden AP without a second scan.

- [x] **[Station-only ESP-IDF build](docs/integration.md#station-only-build).**
  Omit unused roles, radio services and ESP-NOW while keeping WPA3.
  [CedarMAC #12](https://github.com/nuclearcat/cedarmac/issues/12) ·
  [ESP-IDF #14076](https://github.com/espressif/esp-idf/issues/14076) ·
  [ESP-IDF #11753](https://github.com/espressif/esp-idf/issues/11753)
  - [x] Verify WPA3, DHCP, disconnect, reconnect and shutdown with both
    SAE methods and a transition AP on two original M5StickCs.
  - [x] Choose [4–10 receive buffers](docs/integration.md#receive-buffers)
    and test wraparound, partial completions and recovery at the old tail.
  - [x] Compare [flash, static DRAM and IRAM](docs/integration.md#compare-build-sizes)
    across three compiler settings, including RX and TX placement options.
  - [x] Measure [heap, TCP throughput and UDP loss](docs/integration.md#station-heap-and-throughput)
    against a fixed AP and compare socket reader placement on both cores.

## Power management

### What the station does today

`CONFIG_CEDARMAC_MODEM_SLEEP` defaults to off. With it enabled, the
[public API](components/cedarmac/include/cedarmac.h) accepts asynchronous requests to switch
between continuous reception, minimum sleep and maximum sleep through
`cedarmac_set_power_save()`. The boolean `cedarmac_set_modem_sleep()`
switches between continuous reception and the configured sleep policy.
The [ESP-IDF application build](docs/api.md#radio-and-events) accepts
these policies through `esp_wifi_set_ps()`. CedarMAC controls the MAC
and PHY transitions in both builds.

| Mode or feature | CedarMAC status | Wi-Fi association |
| --- | --- | --- |
| Continuous reception (`WIFI_PS_NONE`) | Implemented | Kept |
| Minimum modem sleep (`WIFI_PS_MIN_MODEM`) | Implemented after DHCP | Kept |
| Maximum modem sleep (`WIFI_PS_MAX_MODEM`) | Implemented after DHCP | Kept |
| Configurable listen interval | 1–65535 beacons, default 10 in the station example and 3 in the ESP-IDF API | Advertised at association |
| Disconnected-state modem sleep | Implemented with 1–8 s scan backoff | No active association |
| Modem sleep with DFS | Implemented with ESP-IDF power management | Kept |
| Automatic light sleep | Opt-in with either modem sleep policy after DHCP | Kept |
| [ESP-NOW receive windows](docs/espnow.md#scheduled-receive-windows) | Standalone or station, with interval events | Optional |
| Manual light sleep with driver stop and restart | Timer example | Reconnect on wake |
| Deep sleep with fast reconnection | Timer example with scan fallback | Reconnect after boot |
| [WMM U-APSD](docs/sleep.md#u-apsd) | Optional with modem sleep and a supporting AP | Kept |

The [sleep policy](components/cedarmac/power_save.c) waits for at least 50 ms of
unicast inactivity after DHCP. The AP must acknowledge a Null Data
frame requesting buffering. The [radio task](components/cedarmac/cedarmac.c) checks
for outstanding work, pauses the MAC and turns off the PHY. The CPU
can lower its clock with DFS or enter automatic light sleep when idle.
The Wi-Fi power domain stays on, ADC2 remains reserved, and keys,
DMA buffers, association and IP state survive the nap.

The [association request](components/cedarmac/join.c) advertises the listen interval
selected in menuconfig or at startup. Minimum mode targets the next
delivery traffic indication message (DTIM) within 512 ms. Maximum mode
uses the listen interval within 5 seconds and can skip DTIMs. Both wake
9 ms early. With 102.4 ms beacons, DTIM 2 and ten beacon periods,
the scheduled wake after a DTIM is **195.8 ms** in minimum mode and
**1,015 ms** in maximum mode. A local transmission can wake the radio
earlier. Legacy buffered unicast prompts a return to active mode. Group traffic
extends a 15 ms listening window. Invalid or missed beacons trigger
recovery. See [sleep timing, counters and hardware tests](docs/sleep.md).

### Power management notes

- **Maximum modem sleep.** Configure the listen interval before
  association, use it for scheduling and switch policies at runtime.
  See [sleep tests and measurements](docs/sleep.md#hardware-comparison).
- Measure broadcast and multicast loss across skipped DTIMs on a
  controlled AP. See [ESP-IDF station power saving](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-performance-and-power-save.html).
- **Disconnected operation.** With modem sleep enabled, the station
  [sleeps between unsuccessful scans](docs/sleep.md#sleep-between-scans)
  by default. The first scan and first recovery attempt are immediate.
  The PHY stays awake during scan visits and handshakes. Rejection, key
  failure and TKIP retry deadlines still apply.
- **DFS.** Enable `CONFIG_PM_ENABLE` and `CONFIG_PM_DFS_INIT_AUTO`.
  The [PHY controls](components/cedarmac/radio_phy.c) hold the APB clock at 80 MHz
  while the radio is active. See [clock measurements and the serial
  test](docs/sleep.md#dynamic-frequency-scaling).
- **Automatic light sleep.** Enable `CONFIG_CEDARMAC_LIGHT_SLEEP` with
  modem sleep, ESP-IDF power management and FreeRTOS tickless idle.
  The [hardware checks](docs/sleep.md#automatic-light-sleep) use ESP-IDF's
  successful CPU sleep count separately from PHY-off time.
- **[Manual light sleep](docs/sleep.md#timer-sleep-and-reconnection).** The example
  stops the station, sleeps until a timer fires and restarts Wi-Fi.
- **Deep sleep.** Shut down the radio before sleep. On wake, try
  the last working channel, fall back to the configured scan policy,
  negotiate fresh session keys and restore network connectivity.
  See [ESP32 sleep modes and wake sources](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/system/sleep_modes.html).
- **[WMM U-APSD](docs/sleep.md#u-apsd).** Both roles negotiate delivery
  per access category. Two boards verified trigger delivery, mixed
  categories and legacy power saving with U-APSD disabled on the AP.

### Power measurements to collect

The M5StickC comparison is paused. The initial USB readings are preliminary.
Keep the display, backlight, LEDs, microphone, external boost and IMU off
for both CedarMAC and the ESP-IDF reference.

- **USB input.** On the same board and cable, sample AXP192 VBUS
  voltage and current at 200 Hz for 120 s per mode. Compare a no-radio
  baseline, continuous reception, minimum and maximum modem sleep (listen
  interval 10), active scanning, idle SoftAP and matched TCP/UDP reception.
  Repeat station modes in reverse order. Report mean current, power and
  energy. Verify both battery counter deltas are zero and record any
  battery current indications separately.
- **Battery only, later.** After disconnecting USB, use longer idle
  windows for finer average-current resolution. At a fixed ADC rate,
  record elapsed time, battery voltage and both AXP192 coulomb counters
  at each boundary without clearing them. Save results before reconnecting
  USB. Compare cumulative discharge in mAh and average current per policy.

[Espressif's ESP32 laboratory measurements](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/low-power-mode/low-power-mode-wifi.html)
used a shielded box. DTIM 3 applies to the three connected modes only.
The M5StickC USB input includes board loads and conversion losses.
Comparable ESP32 module supply measurements are still pending.

| Mode | Espressif average current | CedarMAC average current |
| --- | ---: | ---: |
| Modem sleep | 28.81 mA | Pending |
| Modem sleep with DFS | 21.89 mA | Pending |
| Automatic light sleep | 2.33 mA | Pending |
| Deep sleep | 5 µA (0.005 mA) | Pending |

An [earlier comparison](docs/sleep.md#earlier-hardware-comparison) on
WPA2-CCMP, HT20 and DTIM 2 recorded 26.22 s of PHY-off time for ESP-IDF
and 23.55 s for the earlier station in about 30 s. Both answered 10 of
10 probes. Those software timings predate the standalone CedarMAC driver.

- Measure current externally on the same board and supply, recording
  whether the measurement includes the regulator, LEDs and USB adapter.
  Keep AP, channel, beacon period, security, traffic and logging matched.
- Record idle current, wake latency, packet loss, missed beacons and
  reconnects for each connected mode. For deep sleep, report sleep
  current separately from time and energy to reconnect.

## Wi-Fi feature inventory

### Station security

The station supports open networks and WPA, WPA2 and WPA3-Personal with
CCMP/AES. It installs pairwise and group keys, renews group keys and checks
for replays. [WPA3](docs/api.md#wpa3-personal) uses SAE group 19 and
mandatory PMF in the ESP-IDF API build. The station and AP cache verified
SAE sessions in RAM for up to one hour. Each reconnect uses new traffic keys.

- Validate TKIP on hardware. The software tests cover TKIP, including
  key renewal and integrity failures. The hardware path is experimental.
- Add WPA2/WPA3-Enterprise authentication with 802.1X/EAP.
- [Enhanced Open](docs/api.md#enhanced-open) supports OWE-only networks. Open transition partners remain unsupported.

See [ESP-IDF Wi-Fi security features](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-security.html)
and the [in-memory authenticator tests](tests/personal_test.c).

### Connection management

The station supports passive and [active scanning](docs/scan.md) on
channels 1–11, explicit channel selection through 13 where permitted,
and optional channel fallback. Active scans accept matching beacons and
can send directed probes for hidden SSIDs. The default station reconnects
automatically, obtains a DHCP lease and can ping the gateway.

The [ESP-IDF application build](docs/api.md) accepts runtime profiles,
explicit connect, disconnect, stop and restart, blocking and asynchronous
scans and RSSI-ordered results. A second ESP32 running Espressif's
hidden AP verified directed discovery, reconnect and buffered delivery
during maximum modem sleep.

Investigate intermittent first-scan misses in `tests/wifi_pair.py --case hidden`.
The first directed scan sometimes missed the test AP with automatic
light sleep both enabled and disabled, before association. In a separate
run each build found the AP on 12 of 12 consecutive directed scans.

Both station builds can [rank compatible APs by RSSI](docs/scan.md#signal-selection)
and recheck the winner before authentication. The API station can
[prefer WPA3 and retry each candidate](docs/scan.md#candidate-retries).
The standalone build
supports [four saved networks](docs/scan.md#saved-networks).
The application build keeps one profile per role in RAM and can
[save both profiles in NVS](docs/api.md#flash-storage).

Both CedarMAC and ESP-IDF stations followed a [CedarMAC SoftAP channel
switch](docs/scan.md#channel-switches) without reconnecting.

The station can [roam to another AP](docs/scan.md#roaming) on the
same network by signal strength or BSSID. The paired test measures
the gap between replies across a move and checks the original lease.

[802.11k neighbor reports](docs/scan.md#80211k-neighbor-reports) give
the station channel hints. A SoftAP can publish a list for its clients
and request [link and serving-beacon reports](docs/scan.md#80211k-measurements).
[MBO](docs/api.md#multi-band-operation) adds admission control and
channel preferences within 2.4 GHz.

The station and SoftAP support [802.11v transition management](docs/api.md#bss-transition-management).
Both CedarMAC and ESP-IDF stations declined an unavailable target on
hardware and kept their link. A CedarMAC station also accepted
[solicited and unsolicited moves](docs/api.md#testing-an-accepted-transition-with-two-boards)
to the AP board's next BSSID. Host tests exercise two simultaneous APs.

The station and SoftAP support [802.11r over-the-air FT-PSK](docs/scan.md#80211r-fast-bss-transitions)
with WPA2-CCMP. Two M5StickCs verified handoffs on the same channel
and across channels while retaining the station's DHCP lease.
[FT-SAE](docs/scan.md#ft-sae) adds fast transitions for WPA3 with
required PMF, including two SoftAP identities under one controller.

### MAC and 802.11n

The station supports 802.11b/g/n with single-stream HT20, optional HT40,
MCS 0–7, short guard intervals, automatic rate adaptation and legacy
fallback. HT requires WMM and an open, WPA2-CCMP or WPA3-CCMP link. The receiver
validates each A-MSDU before delivering its subframes. The station can
[aggregate up to eight queued frames](docs/ht.md#transmit-a-mpdus) on one TID
and retry missing members individually.

The station can maintain [two receive agreements](docs/ht.md#two-receive-agreements)
and [eight transmit agreements](docs/ht.md#multiple-transmit-agreements) concurrently.
The peer may accept fewer. The [SoftAP receiver](docs/softap.md#receiving-a-mpdus)
has three additional agreements shared across its clients.

For links that need smaller MPDUs, the station and SoftAP can
[fragment and reassemble unicast data](docs/ht.md#fragmentation-and-reassembly).
Enabling transmit fragmentation turns off transmit aggregation.

See [Classic Bluetooth](docs/integration.md#classic-interoperability-results)
for the simultaneous Wi-Fi and L2CAP results and the remaining work in item 7.

See [HT negotiation and aggregation](docs/ht.md) and
[radio behavior and measurements](docs/radio.md).

### Operating modes and APIs

Station mode uses ESP-NETIF and lwIP. [SoftAP](docs/softap.md)
supports WPA2-CCMP, an explicit open test mode, an optional hidden SSID,
four clients by default, per-client rate selection, WMM, HT20, DHCP and a
local HTTP page. The API also accepts WPA3-only, WPA2/WPA3 transition
and OWE-only AP profiles. A single AP supports [optional HT40](docs/softap.md#ht40).
[Two virtual APs](docs/softap.md#two-virtual-softap-networks) can serve
separate IPv4 networks on one 20 MHz channel in AP-only mode.
The [combined mode](docs/softap.md#simultaneous-station-and-ap)
uses one radio and keeps the AP on the same channel
during station reconnects. The [passive monitor](docs/monitor.md)
runs standalone or alongside either or both roles. It supports ESP-IDF
receive callbacks and type and control-subtype filters.
[ESP-NOW](docs/espnow.md) supports standalone use, station, SoftAP
and combined mode. Two ESP32 boards verified clear broadcast,
clear and protected unicast, key changes, 802.11b/g/n rates and
temporary channel requests against ESP-IDF. Both boards also tested
[scheduled receive windows](docs/espnow.md#scheduled-receive-windows)
and local transmission between windows.
[CSI reporting](docs/csi.md) supports the ESP-IDF configuration,
enable and callback functions and the ESP32 first-word indicator.
The [ESP-IDF application layer](docs/api.md) defines 89 of 89 baseline
`esp_wifi.h` functions. [Two optional calls](docs/idf-compatibility.md#conditional-wi-fi-calls)
remain missing. The baseline includes the
SDK's no-op fast-connect cleanup call and four [FTM compatibility calls](docs/api.md#fine-timing-measurement).
Ranging is unavailable on the original ESP32. The same test application
on two M5StickC boards verified both APSTA links and a station reconnect
while its AP stayed up. Both boards also exchanged
[vendor information elements](docs/api.md#vendor-information-elements)
in beacons, probes and association frames. The same test markers let
each board verify management frame rates with 11b transmission
[disabled and restored](docs/api.md#radio-and-events).
The [radio tests](docs/api.md#two-board-radio-test) cover raw frames,
temporary channel changes, action responses and cancellation. Both
stations also kept a WPA2 association through a 400 ms channel visit.

See [hardware validation](#-hardware-validation) for the remaining
multi-client, ESP-NOW, monitoring and CSI tests.

- [x] Compare the stock ESP32 driver and CedarMAC in the [same test
  application](tests/idf_behavior). Record [return codes, output fields
  and ordered events](tests/idf_behavior/esp32.txt) for ESP-IDF v6.1.1.
- [x] Check lifecycle errors, ordered stop events, channel changes,
  overlapping scans and [running role changes](docs/api.md#changing-roles-while-running).
  Test live role changes on two boards and reproduce the
  [software API comparison](docs/idf-behavior.md#results) on five boots per driver.
- [x] Document the [remaining differences](docs/idf-behavior.md#priorities)
  under item 4. Keep the [link check](cmake/verify_wifi.cmake) that
  excludes stock Wi-Fi MAC and supplicant archives.

## Verification for each change

1. Extend the relevant [host tests](tests/run.sh) and run
   `./tests/run.sh`. For sleep changes, check boundary conditions in
   [beacon scheduling](tests/power_save_test.c) and
   [scan retries](tests/join_test.c). Check the
   [PHY lock lifetime](tests/radio_phy_test.c) and serial reporting in
   [the monitor tests](tests/serial_host.py).
2. Follow the [build instructions](README.md#standalone-run) and run
   `idf.py build` with the feature enabled and disabled where applicable.
   Check that the firmware still passes the link check.
3. For modem sleep on a WPA2 test network, run
   `python tests/serial_test.py --security wpa2 --expect sleep` from a
   Linux host with a route to the board. This resets the board and
   checks DHCP, ten spaced echo replies, buffered traffic and continued
   sleep on the same association. Add `--sleep-policy max --listen-interval 10`
   to check timing for that configuration. With
   `CONFIG_CEDARMAC_DFS_REPORT` enabled, add `--require-dfs` to check
   clock modes and radio lock activity or `--require-light-sleep` to
   verify successful CPU sleep entries. For disconnected sleep,
   [check the retry cap and recovery](docs/sleep.md#check-an-absent-ap-and-recovery)
   with `--expect scan-sleep` and `--require-scan-sleep` in separate runs.
4. For SoftAP, use the [phone test](docs/softap.md#phone-test) and
   `python tests/softap_serial.py --reconnect` with the test page enabled.
   Add `--require-station` to check both roles on one channel and
   `--require-ht` to check HT20 in both directions.
5. For API changes, run the [coverage check](docs/api.md#try-a-passive-scan)
   and [two-board tests](docs/api.md#two-board-wi-fi-test).
6. Record the board, firmware revision, build settings, reference result
   and observed limitations in the relevant document under [docs](docs/).
   Keep credentials and private build artifacts out of Git.
