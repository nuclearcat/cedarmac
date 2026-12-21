# Feature comparison

IDF refers to [Espressif’s stock driver](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html)
for the `esp32` target in ESP-IDF v6.1.1. Both drivers run on the ESP32.
The symbols describe support. See [tests on ESP32 boards](TESTING.md)
for the setups, results and remaining hardware checks.

✅ Supported · 🟡 Partial · ❌ Missing

| Feature and CedarMAC limits | CedarMAC | [IDF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html) |
| --- | :---: | :---: |
| [Station, SoftAP and APSTA](docs/softap.md)<br>*One shared channel, [four AP clients by default](docs/api.md#sharing-pairwise-keys). [IPv4 NAT](docs/softap.md#ipv4-routing-and-nat) and [relay OTA with rollback](docs/softap.md#relay-management-and-ota) tested over the air.* | ✅ | ✅ |
| [802.11b/g/n](docs/ht.md)<br>*Station and [SoftAP](docs/softap.md#ht40) HT20/HT40* | ✅ | ✅ |
| [A-MPDU / A-MSDU](docs/ht.md#receive-path)<br>*Station supports up to [eight TX](docs/ht.md#multiple-transmit-agreements) and [two RX](docs/ht.md#two-receive-agreements) Block ACK agreements, plus [paired A-MSDU TX](docs/ht.md#transmit-a-msdus)* | 🟡 | ✅ |
| [Active, passive and hidden scans](docs/scan.md)<br>*Optional directed probes* | ✅ | ✅ |
| [SmartConfig](docs/smartconfig.md)<br>*Enable `CONFIG_CEDARMAC_SMARTCONFIG=y`. Encrypted ESPTouch v2 passed with a [Linux laptop and two M5StickCs](docs/smartconfig.md#laptop-and-two-esp32-boards). ESPTouch v1, AirKiss and combined mode have software tests only. Phone tests pending.* | 🟡 | ✅ |
| [Wi-Fi Easy Connect (DPP)](docs/idf-compatibility.md#wi-fi-easy-connect)<br>*Stock supports the QR enrollee. [Both CedarMAC roles are planned](TODO.md#wi-fi-easy-connect-milestones).* | ❌ | ✅ |
| [WPS station enrollee and SoftAP registrar](docs/idf-compatibility.md#link-coverage) | ❌ | ✅ |
| [Roaming](docs/scan.md#roaming)<br>*802.11k neighbors and [measurements](docs/scan.md#80211k-measurements), 11v BTM, 11r FT-PSK and FT-SAE. [Two boards](docs/api.md#wi-fi-roles-and-roaming) tested handoffs. Both [SDK roaming examples](docs/idf-compatibility.md#sdk-examples) passed software startup checks with their original [2.4 GHz MBO](docs/api.md#multi-band-operation) settings.* | 🟡 | ✅ |
| Open, WPA and WPA2-Personal<br>*Legacy WPA on station only* | ✅ | ✅ |
| [WPA3-Personal](docs/api.md#wpa3-personal)<br>*Station and SoftAP, SAE group 19, WPA2/WPA3 transition mode* | ✅ | ✅ |
| [Protected management frames](docs/api.md#protected-management-frames)<br>*Optional or required, CCMP and BIP-CMAC-128* | ✅ | ✅ |
| [Enhanced Open](docs/api.md#enhanced-open)<br>*OWE-only station and SoftAP, group 19* | ✅ | ✅ |
| [Enterprise](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-security.html) | ❌ | ✅ |
| [ESP-MESH](docs/idf-compatibility.md#link-coverage) | ❌ | ✅ |
| [Wi-Fi Aware (NAN)](docs/idf-compatibility.md#sdk-examples) | ❌ | ✅ |
| [Modem sleep and dynamic frequency scaling](docs/sleep.md)<br>*Minimum, maximum and configurable listen interval* | ✅ | ✅ |
| [Automatic light sleep while connected](docs/sleep.md#automatic-light-sleep)<br>*Opt in with either modem sleep policy after DHCP* | ✅ | ✅ |
| [Manual light sleep and deep sleep](docs/sleep.md#timer-sleep-and-reconnection)<br>*Timer example with station restart and channel fallback* | ✅ | ✅ |
| [ESP-NOW](docs/espnow.md)<br>*v1/v2, broadcast, CCMP and [channel switching](docs/espnow.md#temporary-channels)* | ✅ | ✅ |
| [Scheduled ESP-NOW wake windows](docs/espnow.md#scheduled-receive-windows)<br>*Standalone or station, millisecond intervals and receive windows* | ✅ | ✅ |
| [Monitor mode](docs/monitor.md) and [CSI](docs/csi.md)<br>*Receive filters and channel estimates* | ✅ | ✅ |
| [Country settings](docs/api.md#country-settings)<br>*Channels 1–13, automatic or manual* | ✅ | ✅ |
| [Transmit power control](docs/api.md#transmit-power)<br>*Calibrated PHY limit and readback* | ✅ | ✅ |
| [Dynamic carrier sense](docs/api.md#dynamic-carrier-sense)<br>*Station sensitivity follows the AP beacon signal* | ✅ | ✅ |
| [Raw 802.11 transmission](docs/api.md#raw-80211-transmission)<br>*Discovery, action and non-QoS data frames* | ✅ | ✅ |
| [Off-channel requests](docs/api.md#off-channel-requests)<br>*Station visits up to 500 ms while connected, AP stays on its channel* | 🟡 | ✅ |
| [Wi-Fi and Bluetooth coexistence](docs/integration.md#bluetooth-le)<br>*One NimBLE link passed traffic and restart tests. With the [optional proprietary scheduler](docs/integration.md#optional-classic-scheduler), one laptop L2CAP link passed both startup orders. [Sustained Wi-Fi traffic](docs/sleep.md#matched-channel-tests) and [Classic on both boards](docs/integration.md#classic-on-both-esp32-boards) still have failures.* | 🟡 | ✅ |
| [FTM ranging](docs/api.md#fine-timing-measurement)<br>*Compatibility calls only* | ❌ | ❌ |
| [Wi-Fi API](docs/api.md#api-inventory)<br>*89 of 89 baseline `esp_wifi.h` functions, [custom interfaces](docs/api.md#custom-wi-fi-interfaces), [ESP-NETIF drivers](docs/api.md#low-level-wi-fi-drivers) and [AP client IPv4 lookup](docs/idf-compatibility.md#softap-client-addresses). [Two optional calls](docs/idf-compatibility.md#conditional-wi-fi-calls) remain missing.* | 🟡 | ✅ |
| [Flash-backed profiles](docs/api.md#flash-storage)<br>*Opt in with `CONFIG_CEDARMAC_NVS=y`. [Stock profiles need migration](docs/idf-compatibility.md#stored-profiles). [Two M5StickC Plus2 boards](docs/api.md#test-with-a-disposable-partition) passed five boots each, including profile restore and reset.* | ✅ | ✅ |

The [ESP-IDF compatibility audit](docs/idf-compatibility.md) covers
[301 functions in 18 headers](tests/idf_compat/esp32.csv), 18 SDK examples
and [23 configuration checks](tests/idf_profiles/esp32.csv). The [porting guide](docs/integration.md#porting-an-existing-project)
lists settings to review when switching drivers.

The [IPv4 relay example](examples/ipv4_relay/) extends Wi-Fi to one device
without WDS or NAT. Your router gives the device and the ESP32 separate
DHCP leases. LAN applications can connect directly to the device and
optionally discover it over one UDP broadcast port.

CedarMAC can host [two SoftAP networks on one ESP32 radio](docs/softap.md#two-virtual-softap-networks).
Each has its own SSID, BSSID, keys and IPv4 DHCP server.
Both use the same 20 MHz channel. The second AP occupies the station
receiver, so an upstream Wi-Fi connection is unavailable.

**ESP-MESH and WAPI** are under [feasibility review](TODO.md#feasibility-studies).

Two M5StickCs verified [four-address Wi-Fi with a CedarMAC station and SoftAP](docs/wds.md#two-board-radio-test),
the [station incident recorder](docs/api.md#station-incident-recorder),
[live link quality](docs/api.md#live-link-quality),
[multi-SSID scans](docs/api.md#multi-ssid-scans) and
[joining from scan results](docs/api.md#connect-from-a-scan-result).
The [community checklist](TODO.md#implementing-community-wishes) tracks testing for
[ESP-NOW deadlines](docs/espnow.md#retry-limits-and-packet-deadlines),
[independent retries](docs/espnow.md#independent-retries),
[wired Ethernet bridging](docs/wds.md#volunteer-hardware-check) and [ad-hoc Wi-Fi](docs/ibss.md).

[Hardware tests](TESTING.md) · [Driver internals](docs/guide.md#what-runs-on-the-board)
