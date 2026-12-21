# ESP-IDF compatibility on the original ESP32

**CedarMAC defines all 89 functions in the baseline `esp_wifi.h` build.**
Applications that use other Wi-Fi headers or optional SDK settings need
additional checks. Of 18 unmodified ESP-IDF examples, 10 built with CedarMAC
using the examples' defaults.

**On hardware**, an M5StickC running the unchanged [ESP-IDF station
example](api.md#esp-idf-station-example) joined a second board’s stock WPA2 AP,
obtained a lease and reconnected after an AP restart. Both connections
passed five pings. See also the [two-board API checks](idf-behavior.md)
and [other over-the-air tests](../TESTING.md).

**In software**, we used ESP Emulator 1.6.0 for the SDK startup checks,
profile tests and [API comparison](idf-behavior.md#results). The initial
audit used CedarMAC `6384df7` and ESP-IDF v6.1.1 (`051e4c4`) on `esp32`.
For a port, check
[project settings](integration.md#porting-an-existing-project), then
[link coverage](#link-coverage), [profile acceptance](#configuration-checks)
and [event behavior](idf-behavior.md#results) separately.

## SDK examples

All 18 projects built with stock ESP-IDF. Each used its own defaults, a
fresh build directory and `IDF_COMPONENT_MANAGER=0`. The CedarMAC builds
added the checkout's `components` directory. Paths below start at
[ESP-IDF's examples directory](https://github.com/espressif/esp-idf/tree/v6.1.1/examples).

| CedarMAC result | Count | Examples |
| --- | ---: | --- |
| Built | 6 | `wifi/getting_started/station`, `wifi/getting_started/softAP`, `wifi/fast_scan`, `wifi/scan`, `wifi/softap_sta`, `wifi/espnow` |
| Built with a settings difference | 2 | `wifi/power_save` ignored `CONFIG_ESP_WIFI_SLP_IRAM_OPT`. See also [optional beacon sampling](#conditional-wi-fi-calls). `wifi/wifi_nvs_config` built even though [stored profiles](#stored-profiles) differ. |
| Built and passed the software startup check | 2 | `wifi/roaming/roaming_11kvr`, `wifi/roaming/roaming_app` |
| Failed to link until enabled | 1 | `wifi/smart_config` built with `CONFIG_CEDARMAC_SMARTCONFIG=y`, bringing the total to **11 of 18**. |
| Failed to link | 5 | `wifi/wps`, `wifi/wps_softap_registrar`, `wifi/wifi_enterprise`, `wifi/wifi_eap_fast`, `mesh/internal_communication` |
| Failed to compile | 2 | `wifi/wifi_aware/nan_publisher` and `wifi/wifi_aware/usd_publisher` lacked the configured NAN declarations. |

The [roaming test](../tests/idf_compat/roaming.py) builds the SDK sources
with their [stock MBO and RRM settings](integration.md#porting-an-existing-project).
Across three virtual boots per driver, `roaming_11kvr`
returned from `app_main` and `roaming_app` printed `wifi_init_sta finished`.
Both request `sta.mbo_enabled`. Overriding `CONFIG_CEDARMAC_MBO=n`
reproduced the original failure on all six control boots. In each case
`esp_wifi_set_config()` returned `ESP_ERR_NOT_SUPPORTED` and the example
aborted. This test ends before association or a live roam.

The [settings check](../tools/check_wifi_config.py) still reports
`CONFIG_ESP_WIFI_SCAN_CACHE` for both projects. In `roaming_app`, the
stock `CONFIG_ESP_WIFI_ENABLE_ROAMING_APP` is also absent and SoftAP
stays compiled in despite `CONFIG_ESP_WIFI_SOFTAP_SUPPORT=n`.
Copying a stock configuration preserves the two roaming feature settings
while keeping CedarMAC profiles in RAM.

In the [software startup test](smartconfig.md#software-tests), the SmartConfig
example reached `Scan done` on stock and on CedarMAC with SmartConfig enabled,
including an ESPTouch-only build. The [over-the-air provisioning test](smartconfig.md#laptop-and-two-esp32-boards)
used CedarMAC’s example. The [DPP example](#wi-fi-easy-connect) was separate.

## Link coverage

Search the [function-by-function CSV](../tests/idf_compat/esp32.csv)
by header or name. Each driver has one of three results. `linked` means
the final ELF retained the function. `declared only` means the header
exposed it but the linker found no definition. `absent` means that
configuration exposed no declaration. The [expanded check](#how-the-checks-were-run)
tests these results without calling the functions.

Across 18 installed Wi-Fi and supplicant headers, the expanded builds
exposed **301 distinct functions**. Stock linked 286 and CedarMAC linked
142. They shared 141. Of the **145 stock-only functions**, 127 were
still declared in the CedarMAC build, so a source file could compile and
then fail to link. The other 18 declarations were the 17 NAN functions
and the beacon sampling call.

| Area | Stock-only functions | Scope |
| --- | ---: | --- |
| [ESP-MESH](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp-wifi-mesh.html) | 84 | 83 in `esp_mesh.h` and `esp_netif_create_default_wifi_mesh_netifs()` |
| [Enterprise](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-security.html) | 24 | `esp_eap_client.h`, including station Enterprise enable and disable |
| [Wi-Fi Aware](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/wifi_aware) | 19 | 17 in `esp_nan.h` including experimental unsynchronized discovery, plus `esp_netif_create_default_wifi_nan()` and `esp_wifi_set_default_wifi_nan_handlers()` |
| WPS | 6 | `esp_wps.h` has enable, disable and start for the [station enrollee](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/wps) and [SoftAP registrar](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/wps_softap_registrar). |
| [Wi-Fi Easy Connect](#wi-fi-easy-connect) | 6 | All six `esp_supp_dpp_*` functions in `esp_dpp.h` |
| [Supplicant utilities](#interface-and-supplicant-helpers) | 4 | `esp_supplicant_init()`, `esp_supplicant_deinit()` and `esp_supplicant_disable_pmk_caching()` in `esp_wpa.h`, plus `esp_supplicant_str_to_mac()` in `esp_supplicant_utils.h` |
| [Conditional Wi-Fi calls](#conditional-wi-fi-calls) | 2 | Coexistence power management and beacon sampling in `esp_wifi.h` |

With the relevant options enabled, both drivers linked the nine station
and AP helpers in `esp_wifi_default.h`, the [client IPv4 lookup](#softap-client-addresses)
in `esp_wifi_ap_get_sta_list.h`, the seven [interface helpers](#interface-and-supplicant-helpers)
in `esp_wifi_netif.h`, all 22 functions in `esp_now.h`,
seven in `esp_smartconfig.h`, both [SmartConfig ACK helpers](smartconfig.md#controlling-replies)
in `smartconfig_ack.h`, two each in `esp_rrm.h` and `esp_wnm.h`,
and one in `esp_mbo.h`. Neither driver linked the 14 functions in
`esp_wifi_he.h` on this chip. The totals include low-level helpers and
exclude event bases, data objects, private headers and remote Wi-Fi.
Counting functions gives extra weight to large interfaces such as mesh.

### Interface and supplicant helpers

Six [interface functions](api.md#low-level-wi-fi-drivers) are available
by default. The seventh, `esp_wifi_netif_set_static_neighbor()`, requires
`CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES=y`. All 46 [comparison
rows](../tests/idf_behavior/esp32.txt) matched stock. These include the
STA and AP readiness flags, initial MAC reads, callback registration
before and after initialization, IPv6 address derivation and adding and
removing an AP neighbor. Removing it again returned `ESP_FAIL` on both.
The [header](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi_netif.h#L95-L117)
describes a down interface as an invalid state. In the API comparison both
drivers accepted neighbor changes after explicit callback registration
before start and on the default AP after stop. Both rejected changes
before registration and after driver destruction.
The [CedarMAC lifecycle test](api.md#interface-checks) received DHCP
traffic through a custom callback on full, station-only and dual-SSID builds.

ESP-IDF's [default event handlers](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/src/wifi_default.c)
and [mesh network example](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/mesh/ip_internal_network/main/mesh_netif.c#L310)
register receive callbacks. The SDK's [NAN component](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/wifi_apps/nan_app/src/nan_app.c)
also uses the IPv6 helpers. ESP-MESH and NAN still need their own APIs.

Among the SDK example C sources, the [NAN console](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/wifi/wifi_aware/nan_console/main/nan_main.c#L557)
calls `esp_supplicant_str_to_mac()`. No example directly calls the other
three missing supplicant functions. The [stock Wi-Fi component](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/src/wifi_init.c)
calls the init and deinit functions internally.

### Conditional Wi-Fi calls

| `esp_wifi.h` configuration | Declarations | Stock links | CedarMAC links | Shared |
| --- | ---: | ---: | ---: | ---: |
| [Baseline](api.md#api-inventory) | 89 | 88 | 89 | 88 |
| Expanded | 91 | 90 | 89 | 88 |

The declaration count combines both drivers' headers. Two options explain
the increase on stock.

- [Coexistence power management](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1762-L1776)
  with `CONFIG_ESP_COEX_POWER_MANAGEMENT=y` and the
  [Classic Bluetooth settings](../tests/sdkconfig.classic.defaults) exposes
  `esp_wifi_coex_pwr_configure()` in both builds. Only stock defines it.
  The CedarMAC archive check reports **89 of 90** with this option.
  The [Classic scheduler](integration.md#optional-classic-scheduler)
  arbitrates radio access. It provides no runtime switch for this
  power policy. Guarding a call with the SDK option alone can still
  cause a link failure.
- [Beacon sampling](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi.h#L1890-L1902)
  with `CONFIG_ESP_WIFI_SLP_BEACON_LOST_OPT=y` and
  `CONFIG_ESP_WIFI_SLP_SAMPLE_BEACON_FEATURE=y` exposes
  `esp_wifi_beacon_offset_sample_beacon()` on stock. The [sampling
  option](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/Kconfig#L533-L545)
  also requires enhanced light sleep to be off. CedarMAC lacks both
  Wi-Fi options and the sampler. It does not emit the unstable-offset
  event.

**A successful build can omit resampling.** The [SDK power-save
example](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/wifi/power_save/main/power_save.c#L60-L67)
calls the sampler on `WIFI_EVENT_STA_BEACON_OFFSET_UNSTABLE` when
`CONFIG_EXAMPLE_POWER_SAVE_RESAMPLE=y`. Requesting all three switches
on top of the example's defaults produced two successful builds. Only
stock retained the sampler in the ELF. CedarMAC dropped both Wi-Fi
settings, so the [example option](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/wifi/power_save/main/Kconfig.projbuild#L148-L150)
also stayed off. Applications that require either optional API still
need the stock driver.

Across three virtual boots, the [stock reference](../tests/idf_compat/main/power.c)
returned `ESP_OK` for both coexistence power settings after initialization
and again after DHCP. Sampling returned `ESP_ERR_WIFI_NOT_INIT` before
initialization, `ESP_ERR_WIFI_NOT_STARTED` before start and after stop,
and `ESP_OK` after DHCP. These results cover call acceptance. The test
does not measure power consumption, Bluetooth traffic or beacon timing.

Only CedarMAC defines `esp_wifi_get_csi_config()` on this target. The
SDK declares it, so the [behavior test](idf-behavior.md#results) skips
two stock getter calls and compares 417 other calls.

## Configuration checks

The [software profile test](../tests/idf_profiles/main/app.c) tried flash storage,
switched to RAM and tested 22 profiles in APSTA without starting Wi-Fi.
It checked each `esp_wifi_set_config()` result and called `esp_wifi_get_config()`
after every success. All selected fields matched stock on the profiles
CedarMAC accepted. The [expected results](../tests/idf_profiles/esp32.csv)
list the four return codes and the common readback for each accepted case.
Each build repeated its results over three fresh boots. The cases deliberately
exercise differences. Acceptance alone says nothing about authentication,
traffic or how many clients can connect.

| Build | Accepted out of 23 | Cases accepted |
| --- | ---: | --- |
| Stock with optional features | 23 | All cases |
| CedarMAC application defaults | 8 | Station with WPA2, WPA3, 11k/v/r or retries in either scan mode. SoftAP with WPA2, WPA3 or mixed WPA2/WPA3. |
| CedarMAC with NVS, MBO, RRM measurements and OWE for both roles | 12 | Adds flash storage, station MBO and both OWE profiles |
| Same options plus [key sharing](api.md#sharing-pairwise-keys) | 13 | Adds a WPA2 SoftAP configured for eight clients |

To reproduce the 12 accepted cases, use the [porting guide's settings](integration.md#porting-an-existing-project)
for NVS, MBO, RRM measurements and OWE.
The eight-client case returned `ESP_ERR_INVALID_ARG` until the build
enabled `CONFIG_CEDARMAC_KEY_SPLIT=y` and the application set
`cfg.espnow_max_encrypt_num = 2` before initialization.
The remaining ten cases returned `ESP_ERR_NOT_SUPPORTED`.

| Role | Rejected settings |
| --- | --- |
| Station | Transition Disable, an SAE H2E password identifier, SAE-PK only, WAPI-PSK, WPA2-Enterprise and DPP |
| SoftAP | Transition Disable, BSS Max Idle, `wpa3_compatible_mode` and mixed WPA/WPA2 with TKIP and CCMP |

All four builds returned `failure_retry_cnt = 2` with both scan methods.
The [failed-join comparison](idf-behavior.md#connection-retries) also
checks how many times each driver starts authentication.
The AP's `wpa3_compatible_mode` flag is separate from ordinary
[WPA2/WPA3 transition mode](api.md#wpa3-personal), which passed.

### Stored profiles

Two M5StickC Plus2 boards [saved and reset CedarMAC profiles](api.md#test-with-a-disposable-partition)
in physical flash. A separate software test checked whether CedarMAC
reads stock profiles.
With a [synthetic `nvs.net80211` station record](../tests/idf_profiles/station.csv),
stock returned the saved profile on three clean boots. CedarMAC returned
its defaults on all three boots with storage off and again with
`CONFIG_CEDARMAC_NVS=y`. Both
drivers returned `ESP_OK` from the getter. The test checked the SSID and
password without printing them. The stock SSID and password records
retained their original bytes in every build.
CedarMAC uses [its own record](api.md#flash-storage) in namespace
`cedarmac` under key `wifi`. Plan for reprovisioning or an explicit
application migration when changing drivers.

### SoftAP client addresses

Use [`esp_wifi_ap_get_sta_list_with_ip()`](api.md#softap-client-addresses)
with the default AP interface. The [SDK contract](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi_ap_get_sta_list.h)
selects `WIFI_AP_DEF`.

**Two M5StickCs.** The [paired fragmentation tests](cve-status.md#radio-tests)
checked this lookup with one associated station on both stock and CedarMAC
APs. Before sending traffic, the [runner](https://github.com/nuclearcat/cedarmac/blob/4fdf90af8afd68ce4acbf5763716eecac51bdd1d/tests/wifi_pair.py#L1746-L1755)
required the [AP firmware](https://github.com/nuclearcat/cedarmac/blob/158a62899a5be894a083bab54fab9abd8566bd5f/tests/wifi_pair.c#L1229-L1251)
to match the MAC from the station list and the IPv4 address from
`IP_EVENT_ASSIGNED_IP_TO_CLIENT`. Hardware checks with a static-IP
client and with two SSIDs remain open.

**Software comparison.** The [same application](../tests/idf_behavior/main/app.c)
compares CedarMAC with [Espressif's implementation](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/src/wifi_default_ap.c).

| Input | Stock and CedarMAC |
| --- | --- |
| Null input or output | `ESP_ERR_ESP_NETIF_INVALID_PARAMS` |
| No default AP interface | `ESP_ERR_ESP_NETIF_IF_NOT_READY` |
| Empty station list | `ESP_OK` with zero entries |
| 15 unknown clients, prefilled output | `ESP_OK` with all MAC addresses in order and all IPv4 addresses zero |
| DHCP lease and a different cached address for the same MAC | The DHCP lease wins |
| ARP entry only | The cached address wins |

The [test client](../tests/ap_client_fixture.h) sends a DHCP request
to the AP's own lwIP server over loopback and sets two static ARP entries.
The [interface test](api.md#interface-checks) also verified that neither a
lease nor an ARP entry on `CEDAR_AP_2` appears on `WIFI_AP_DEF`.
CedarMAC rejects counts outside 0–`ESP_WIFI_MAX_CONN_NUM` before writing
the output.

## Wi-Fi Easy Connect

An [802.11v transition request](api.md#bss-transition-management) can
suggest a different BSSID. It carries no credentials for a new SSID.
Wi-Fi Easy Connect uses the Device Provisioning Protocol (DPP) to deliver
a profile. ESP-IDF v6.1.1 exposes the [enrollee API](https://github.com/espressif/esp-idf/blob/v6.1.1/components/wpa_supplicant/esp_supplicant/include/esp_dpp.h)
for receiving profiles. Provisioning another device would require the
proposed [CedarMAC configurator](../TODO.md#wi-fi-easy-connect-milestones).
Both roles remain open in CedarMAC.

- **Stock ESP-IDF build and software test.** The link map placed the protocol, crypto and ESP-IDF
  wrapper in the supplicant's [dpp.c](https://github.com/espressif/esp-idf/blob/v6.1.1/components/wpa_supplicant/src/common/dpp.c),
  [dpp_crypto.c](https://github.com/espressif/esp-idf/blob/v6.1.1/components/wpa_supplicant/src/common/dpp_crypto.c)
  and [esp_dpp.c](https://github.com/espressif/esp-idf/blob/v6.1.1/components/wpa_supplicant/esp_supplicant/src/esp_dpp.c).
  `libnet80211.a` supplied action transmission, channel operations and
  the driver notification for DPP configuration. All 29 lifecycle checks
  passed on each of three virtual boots. Initialization succeeded in STA and
  APSTA. AP-only mode and duplicate initialization returned
  `ESP_ERR_DPP_FAILURE`. QR bootstrap delivered `WIFI_EVENT_DPP_URI_READY`.
  Listening before Wi-Fi start returned `ESP_ERR_INVALID_STATE`.
- **Example build.** The unmodified [enrollee example](https://github.com/espressif/esp-idf/tree/v6.1.1/examples/wifi/wifi_easy_connect/dpp-enrollee)
  reached listening on stock with its QR dependency available locally.
  CedarMAC ignored `CONFIG_ESP_WIFI_DPP_SUPPORT` and failed to link all
  five DPP functions the example calls. The separate probe also called
  `esp_supp_dpp_stop_listen()`, accounting for the sixth missing function.
- **Host library only.** Two instances of the pinned wpa_supplicant
  2.12.2 with OpenSSL completed eight in-memory exchanges. Each QR
  responder role handled WPA2-PSK, WPA3-SAE, two ordered profiles and
  a native DPP Connector with Network Introduction. Neither ESP32 driver
  participated. Phone provisioning and over-the-air joins remain untested.

## How the checks were run

For the baseline [archive check](../tests/idf_api_check.py), activate
ESP-IDF v6.1.1 and run from the CedarMAC root with a fresh configuration.

```sh
idf.py -B build-api -D SDKCONFIG="$PWD/sdkconfig.api" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" build
python tests/idf_api_check.py build-api --missing
```

The [runtime comparison](idf-behavior.md#reproduce-without-boards)
has its own defaults, including CedarMAC NVS and CSI. Five fresh boots
per driver reproduced the baseline and combined AP/HT40 results.

The [profile runner](../tests/idf_profiles/run.py) builds stock, CedarMAC
defaults, [optional features](../tests/idf_profiles/cedar.defaults) and
the same options with [key sharing](../tests/idf_profiles/split.defaults).
It adds the test NVS partition only to private emulator images. Each
boot starts from a fresh copy.

```sh
python tests/idf_profiles/run.py --repeat 3
```

With ESP Emulator on `PATH`, verify the two roaming examples, the
copied settings and the MBO-off controls. Use `--emu` to pass another
path to the emulator.

```sh
python tests/idf_compat/roaming.py --repeat 3
```

Build the [power-save example](../tests/idf_compat/power_save.py) with
resampling requested and check both ELF files. Include `--emu` to run
the separate stock reference with Classic Bluetooth support compiled in.

```sh
python tests/idf_compat/power_save.py --emu esp-emu
```

Run the [expanded link check](../tests/idf_compat/run.py) from the same
directory with an unmodified ESP-IDF checkout. It builds both drivers in
temporary directories without flashing a board. `--missing` lists stock
functions missing from CedarMAC. `--report` saves the observed inventory
for review. Either option can be omitted.

```sh
python tests/idf_compat/run.py --missing --report /tmp/cedar-esp32.csv
```

Both builds use the [Classic Bluetooth defaults](../tests/sdkconfig.classic.defaults)
and [shared options](../tests/idf_compat/sdkconfig.defaults) for SoftAP,
OWE for both roles, static IPv6 neighbors and coexistence power management.
The [stock settings](../tests/idf_compat/stock.defaults) enable experimental
features, both NAN modes, the WPS registrar, DPP, Enterprise, WAPI, roaming,
CSI and beacon sampling. The [CedarMAC settings](../tests/idf_compat/cedar.defaults)
enable NVS, SmartConfig, AirKiss, RRM measurements, MBO, virtual SoftAP
and Bluetooth coexistence.

For each build, GCC's `-aux-info` output identifies external functions in
the [18 headers](../tests/idf_compat/main/probe.c). A diagnostic link
requests every declaration. A second link must retain all the resolved
functions together. The test checks the final ELF with `xtensa-esp32-elf-nm`,
verifies which driver each link map used and compares every row with the
[saved CSV](../tests/idf_compat/esp32.csv). Any change fails the check.
The [stock archive exclusion check](../cmake/verify_wifi.cmake) also runs
on the CedarMAC build.
