# Using ESP-IDF applications with CedarMAC

The [ESP32 hardware results](#hardware-results) cover Espressif’s station
example, AP and station traffic, role changes and reconnects. See
[how we test](../TESTING.md) for the boards and procedures.

The optional compatibility layer defines **89 of 89 functions** declared in
[ESP-IDF v6.1.1's Wi-Fi header](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html)
for the original ESP32 with the configuration below. It supports switching
between station, SoftAP, APSTA and null mode at runtime. Applications use
the SDK's types, function signatures and events. Check the
[porting guide](integration.md#porting-an-existing-project) and
[coverage of optional calls and other headers](idf-compatibility.md#link-coverage)
before relying on this count.
The [interface helpers](#custom-wi-fi-interfaces) also cover the nine
station and AP functions in `esp_wifi_default.h`, the [driver and IPv6
helpers](#low-level-wi-fi-drivers) in `esp_wifi_netif.h` and the
[client IPv4 lookup](#softap-client-addresses) in `esp_wifi_ap_get_sta_list.h`.
For applications that only join a network, the
[station-only build](integration.md#station-only-build) keeps the
`esp_wifi.h` entry points and removes the other roles and ESP-NOW.

The full build can also enable [SmartConfig](smartconfig.md) with
`CONFIG_CEDARMAC_SMARTCONFIG=y`. This adds all seven functions in
`esp_smartconfig.h` for ESPTouch v1, ESPTouch v2, AirKiss and automatic
ESPTouch v1/AirKiss selection. The two [reply helpers](smartconfig.md#controlling-replies)
in `smartconfig_ack.h` use the same session.
Set `CONFIG_CEDARMAC_AIRKISS=n` for an ESPTouch-only build.

## Try a passive scan

Start in the project root with ESP-IDF activated. Check the serial port
before flashing. This replaces the firmware on the selected board.

```sh
cedarmac_api_build() {
    idf.py -B build-api -D SDKCONFIG="$PWD/sdkconfig.api" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" "$@"
}
cedarmac_api_build build
python tests/idf_api_check.py build-api --missing
cedarmac_api_build -p /dev/ttyUSB0 -b 115200 flash monitor
```

The [example](../main/idf_example.c) scans passively, clears its results,
stops Wi-Fi and prints a count. It never joins a network. This build
excludes both local profile headers and the AP test page. The
[link check](../cmake/verify_wifi.cmake) excludes the stock Wi-Fi MAC,
ESP-NOW and supplicant libraries. The ESP32 still needs Espressif's PHY
and RTC libraries.

## Build your own application

For an existing project, [add CedarMAC as an ESP-IDF component](integration.md).
To build another application **inside this repository**, follow the steps below.

Select `CONFIG_CEDARMAC_IDF_API` or use the
[API defaults](../sdkconfig.api.defaults). Pass an absolute path to
a C or C++ file defining `app_main`, or a quoted CMake list of source
paths. Use C linkage for `app_main` in C++.
Choose a separate build directory for each application because CMake
caches `CEDARMAC_IDF_APP`. For example, this builds the
[shutdown test](../tests/idf_lifecycle.c).

```sh
idf.py -B build-life -D SDKCONFIG="$PWD/sdkconfig.life" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/idf_lifecycle.c" build
```

1. Call `esp_netif_init()` and `esp_event_loop_create_default()`. Create
   the default interfaces with `esp_netif_create_default_wifi_sta()` and/or
   `esp_netif_create_default_wifi_ap()`. Register your Wi-Fi and IP event
   handlers before starting.
2. Include `esp_wifi.h` and use `wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT()`.
   The [CedarMAC header](../components/esp_wifi/include/esp_wifi.h) supplies
   defaults for C and C++. The default radio task stack is 20,480 bytes.
   You can increase the stack to 65,536 bytes. For [flash storage](#flash-storage),
   initialize NVS first. Leave the remaining fields at their defaults.
3. Call `esp_wifi_init(&cfg)`, choose storage if needed and use
   `esp_wifi_set_mode()` while stopped. Choose `WIFI_MODE_STA` (default),
   `WIFI_MODE_AP`, `WIFI_MODE_APSTA` or `WIFI_MODE_NULL`. Set the desired
   configuration for each active role unless it was loaded from NVS.
   The AP requires a profile before start. An idle station can scan without one.
   Applications that omit mode selection can opt into
   [`CONFIG_CEDARMAC_IDF_DEFAULT_AP`](idf-behavior.md#initial-mode).
4. Call `esp_wifi_start()`. To join, call `esp_wifi_connect()` explicitly,
   for example from a `WIFI_EVENT_STA_START` handler. A successful return
   starts the attempt. Wait for `WIFI_EVENT_STA_CONNECTED` and then
   `IP_EVENT_STA_GOT_IP` for IPv4 traffic. The application decides when
   to retry after `WIFI_EVENT_STA_DISCONNECTED`.
5. Disconnect before replacing a station profile. Stop Wi-Fi before
   changing the AP profile or interface addresses. See the conditions
   for [live mode changes](#changing-roles-while-running). Release all
   wake locks and deinitialize ESP-NOW before `esp_wifi_stop()`. A stop
   cancels outstanding scans and ends active connections. You can start
   again with the same profiles or call `esp_wifi_restore()` while stopped
   to reset driver settings.
6. For final cleanup, call `esp_wifi_deinit()` and
   `esp_netif_destroy_default_wifi()` for each application-owned interface.
   Interfaces created implicitly on start are released on stop. Unregister
   application event handlers before freeing their context.

## Custom Wi-Fi interfaces

Use `esp_netif_create_wifi()` to choose the interface key, description,
route priority, address settings and DHCP flags. Start with the
inherent configuration for the selected role. For example, after
initializing ESP-NETIF, the event loop and Wi-Fi, a station can use

```c
esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
base.if_key = "MY_STA";
base.if_desc = "example_netif_sta";
base.route_prio = 128;
esp_netif_t *sta = esp_netif_create_wifi(WIFI_IF_STA, &base);
ESP_ERROR_CHECK(sta ? ESP_OK : ESP_FAIL);
ESP_ERROR_CHECK(esp_wifi_set_default_wifi_sta_handlers());
```

For a network interface created by the application with
`esp_netif_new()`, call `esp_netif_attach_wifi_station()` or
`esp_netif_attach_wifi_ap()` instead of creating another interface.
Use the Wi-Fi stack for that role. Attach one interface per role while
stopped. A second attachment or an interface already bound to a driver
returns `ESP_ERR_INVALID_STATE`.

Choose how to handle Wi-Fi events before starting the role.

- Call `esp_wifi_set_default_wifi_sta_handlers()` or
  `esp_wifi_set_default_wifi_ap_handlers()` for automatic interface
  and DHCP handling. Like the SDK, these setters share one policy
  for both interfaces. A default Wi-Fi constructor also enables it.
  CedarMAC invokes the ESP-NETIF actions on the radio task. Repeated
  calls do not register extra event handlers.
- If only custom interfaces are attached, omit both setters to handle
  the ESP-NETIF actions yourself. Stop the interface before detaching.
  While either role runs with manual actions, both handler setters return
  `ESP_ERR_INVALID_STATE` and both default constructors return `NULL`.
  Stop the manual role before enabling automatic actions.

Attached interfaces survive Wi-Fi stop, restart and deinitialization.
After stopping the role, detach the driver and then reuse or release
the interface. The last detach clears the automatic policy.

```c
ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
esp_netif_destroy(sta);
```

`esp_netif_destroy_default_wifi()` combines both steps for an attached
interface. Clearing a running role returns `ESP_ERR_INVALID_STATE`.
The station-only build retains the AP symbols but AP creation returns
`NULL` and the AP attach and handler calls return `ESP_ERR_NOT_SUPPORTED`.
Mesh and NAN constructors are outside this coverage.

### Low-level Wi-Fi drivers

Include [`esp_wifi_netif.h`](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/esp_wifi_netif.h)
when an application needs its own receive callback. The higher-level
constructors already connect Wi-Fi to ESP-NETIF. For a custom station,
start with an unbound `esp_netif_t *sta` created with `esp_netif_new()`.
After Wi-Fi initialization, attach the driver and register the callback.

```c
wifi_netif_driver_t driver = esp_wifi_create_if_driver(WIFI_IF_STA);
ESP_ERROR_CHECK(driver ? ESP_OK : ESP_ERR_NO_MEM);
ESP_ERROR_CHECK(esp_netif_attach(sta, driver));
ESP_ERROR_CHECK(esp_wifi_register_if_rxcb(driver, esp_netif_receive, sta));
```

The callback argument must be the attached interface. Before attachment,
registration returns `ESP_ERR_INVALID_ARG`. After attachment but before
Wi-Fi initialization, it returns `ESP_ERR_INVALID_STATE`. Registering
again replaces the callback. A custom callback runs on the radio task
and owns the input buffer. Forward all four arguments to `esp_netif_receive()`
once to hand the buffer to lwIP, including its release on error.
See [`count_input()`](../tests/idf_netif.c) for a working example.

`esp_wifi_is_if_ready_when_started()` returns true for SoftAP. A station
can receive data after connection. `esp_wifi_get_if_mac()` reads the
Wi-Fi role's MAC after initialization. Attaching a driver preserves the
initial ESP-NETIF MAC until the role starts. Then CedarMAC installs the
radio MAC. Select automatic or manual ESP-NETIF actions as described
[above](#custom-wi-fi-interfaces).

Stop Wi-Fi and bring down any manually started interface before calling
`esp_wifi_destroy_if_driver(driver)`. CedarMAC leaves a live driver in
place. After a successful detach, reuse the interface or call
`esp_netif_destroy(sta)`. For a driver obtained from a high-level
constructor, use the [normal cleanup sequence](#custom-wi-fi-interfaces)
or detach its `esp_netif_get_io_driver()` handle before releasing the
interface. `esp_wifi_clear_default_wifi_driver_and_handlers()` also
releases an explicitly created driver. Destroy each handle only once.

`esp_wifi_netif_get_ip6_linklocal_from_mac()` derives the IPv6 link-local
address using modified EUI-64 with zone zero. With
`CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES=y`, use
`esp_wifi_netif_set_static_neighbor(role, mac, true)` to add that peer
and `false` to remove it. `WIFI_IF_AP` selects the primary AP. The
[mapping becomes available](idf-compatibility.md#interface-and-supplicant-helpers)
when the receive callback is registered. With automatic handling this
happens on AP startup or station connection.

### Interface checks

**On two ESP32 boards**, run the [Wi-Fi test](#two-board-wi-fi-test)
with `--case netif`. It replaces the station interface, reattaches
the same AP interface, tests DHCP and traffic in both directions and
repeats the sequence without rebooting.

The unmodified ESP-IDF v6.1.1 `simple_ota_example`, `mqtt` and
`https_request` examples linked with the full driver and the
station-only driver. These are build checks for the shared
`protocol_examples_common` connection helper. They do not exercise
cloud services or install firmware.

**Software test only.** Run the [lifecycle test](../tests/idf_netif.c)
in ESP Emulator 1.6.0. It uses a [test-only receive adapter](idf-behavior.md#reproduce-without-boards)
for the open test AP. Expect two leases on the high-level interface,
`NETIF custom driver lease` on the third connection and `NETIF PASS`.
The test rejects a duplicate driver and verifies that the old binding
still works. The full build also checks manual and automatic AP startup,
custom AP keys and invalid station list lengths. Append
`;sdkconfig.virtual-ap.defaults` to the defaults list in a fresh build
to check that a synthetic DHCP lease and ARP entry on the second AP stay
out of the primary AP's results. Look for `NETIF second AP lease and ARP isolated`.
With `CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES=y` the test also adds and
removes a static IPv6 neighbor after each station lease.

```sh
idf.py -B build-netif -D SDKCONFIG="$PWD/sdkconfig.netif" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/idf_netif.c" build
python tests/idf_api_check.py build-netif
(
    cd build-netif
    python -m esptool --chip esp32 merge-bin --output flash.bin --pad-to-size 4MB @flash_args
    esp-emu --chip esp32 --firmware flash.bin --net user,net=10.0.2.0/24 \
        --wifi-ssid fixture --wifi-auth open --wifi-password '' --wifi-fw-ap-password '' \
        --timeout 30s --exit-on 'NETIF PASS'
)
```

## Behavior and limits

### Changing roles while running

With both roles built, `esp_wifi_set_mode()` can switch a running radio
between STA, APSTA and AP. Configure the AP profile first, for example
by selecting APSTA and setting both profiles before starting in STA
mode. Adding the AP moves the idle station to the AP channel at HT20.
When removing the AP the station stays on that channel until another
operation retunes it.

- Stop before entering or leaving null mode. Use a disconnected
  station. Finish any scan, join, channel switch or temporary channel
  visit, release wake locks and deinitialize ESP-NOW first.
- An AP can retain its clients and DHCP server while an idle station
  is added or removed. Removing an AP with associated clients returns
  `ESP_ERR_WIFI_STATE`. Use an explicit stop to close all links.
- Only the roles that leave or enter send their stop or start events.
  The worker reserves new interfaces before saving the mode in NVS.
  On failure it releases the extra resources and restores the old
  channel. If that retune fails too, it stops Wi-Fi.

Run [the two-board test](#two-board-wi-fi-test) with `--case live-roles`.
It checks event order at each change, an ESP-IDF station's original
association and lease, pings in both directions, refusal to remove a
busy AP and a final station join on the same radio start.

### Network profiles

- Zero-initialize `wifi_config_t`. Use one SSID of 1–32 bytes per profile.
  The station name ends at the first zero or the end of the field.
  The AP also accepts an explicit `ssid_len`. Embedded zeros are unsupported.
- WPA and WPA2 take an 8–63 byte passphrase or 64 hexadecimal PSK digits.
  Set `sta.threshold.authmode = WIFI_AUTH_WPA_PSK` explicitly for legacy WPA.
  An open network uses `WIFI_AUTH_OPEN` and an empty password.
  [Enhanced Open](#enhanced-open) uses a separate OWE-only profile.
- For a **WPA3-only station**, set `sta.threshold.authmode = WIFI_AUTH_WPA3_PSK`.
  CedarMAC also treats the `WIFI_AUTH_WPA2_WPA3_PSK` station threshold as
  a WPA3 minimum. SAE needs the original password (1–63 bytes). With a
  WPA2 minimum, a passphrase enables SAE on transition networks and PSK
  on WPA2 networks. A precomputed WPA2 key can only select PSK.
  `WIFI_EVENT_STA_CONNECTED` reports the negotiated mode.
  `esp_wifi_sta_get_ap_info()` normally reports a transition AP as
  `WIFI_AUTH_WPA2_WPA3_PSK`. After [explicitly disabling PMF](#protected-management-frames),
  the station joins with WPA2 and reports `WIFI_AUTH_WPA2_PSK`.
  A separate scan still reports both suites.
- The AP supports open, [Enhanced Open](#enhanced-open), WPA2-Personal,
  WPA3-Personal and mixed WPA2/WPA3.
  It supports hidden names, [four clients by default](#sharing-pairwise-keys),
  and [configurable beacon, DTIM and group renewal intervals](softap.md#ap-timing).
  Protected networks use CCMP. Use `esp_wifi_ap_get_sta_aid()` to find
  an associated client's ID. An ID of zero in `esp_wifi_deauth_sta()`
  disconnects all clients of this local AP. See [SoftAP client addresses](#softap-client-addresses)
  to match stations to their IPv4 addresses.
- To host [two SSIDs](softap.md#two-virtual-softap-networks) on the same
  channel, enable `CONFIG_CEDARMAC_VIRTUAL_AP` and set `WIFI_MODE_AP`.
  Configure the primary AP with `esp_wifi_set_config()` and the second
  with `cedarmac_ap_set_virtual()` before starting Wi-Fi. The second
  profile stays in RAM. The standard AP list and events cover the primary
  AP. Use `cedarmac_ap_get_virtual_sta_list()` for the second.
- **Protect profile buffers.** `esp_wifi_get_config()` can return the
  current password. Unused bytes in the stored name and password fields
  are zeroed. Stop preserves the profiles in RAM. Restore, replacement
  and deinit clear the old in-memory profiles. A reset, reinitialization
  or change of storage while another task prepares a profile invalidates
  that request. A stale submission returns `ESP_ERR_WIFI_STATE`. Clear
  application copies as well. A credential compiled into
  an application remains readable from the firmware.

### SoftAP client addresses

Include `esp_wifi_ap_get_sta_list.h` alongside `esp_wifi.h`. For the
default AP, take a snapshot of the associated stations, then look up
their addresses on `WIFI_AP_DEF`.

```c
wifi_sta_list_t clients;
wifi_sta_mac_ip_list_t addresses;
ESP_ERROR_CHECK(esp_wifi_ap_get_sta_list(&clients));
ESP_ERROR_CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &addresses));
```

The output preserves the supplied MAC addresses and their order. A DHCP
lease takes precedence over an ARP cache entry. A zero `ip.addr` means
the address is unknown, which can happen before the client obtains a
lease. A client list can go stale between calls. Refresh it when stations
join or leave.

The helper returns `ESP_ERR_ESP_NETIF_IF_NOT_READY` without `WIFI_AP_DEF`.
For a custom AP key or the [second SoftAP](softap.md#configure-an-application),
use the correct ESP-NETIF handle with `esp_netif_dhcps_get_clients_by_mac()`
and `esp_netif_arp_get_client_by_mac()`. See the [comparison with ESP-IDF](idf-compatibility.md#softap-client-addresses).

### Flash storage

Profiles stay in RAM by default. Enable **Component config → CedarMAC Wi-Fi →
Persist ESP-IDF Wi-Fi settings in NVS** (`CONFIG_CEDARMAC_NVS=y`) to keep
settings across reboots. Add `nvs_flash` to the application's `PRIV_REQUIRES`.
The default NVS partition will contain configured passwords or PSKs.
Use [ESP-IDF NVS encryption](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/storage/nvs_encryption.html)
to protect them at rest.

```c
#include "esp_wifi.h"
#include "nvs_flash.h"

// Call after setting up ESP-NETIF and the default event loop.
void init_wifi_with_storage(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));  // Loads saved settings
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));  // Optional with NVS enabled
}
```

Configure the mode and profiles on first use. On subsequent boots, read
them with `esp_wifi_get_mode()` and `esp_wifi_get_config()`. The application
still calls `esp_wifi_start()` and requests a station connection.

| Operation | Effect |
| --- | --- |
| `WIFI_STORAGE_FLASH` | Subsequent changes to mode, station or AP profile, protocol, bandwidth and local country policy are saved. Identical settings skip the write. |
| `WIFI_STORAGE_RAM` | Subsequent changes stay in memory. Switching back to flash neither reloads saved values nor copies temporary credentials to flash. |
| `cfg.nvs_enable = false` before init | Skips all Wi-Fi settings reads and writes for this session, even if flash is selected later. |
| `esp_wifi_stop()` or `esp_wifi_deinit()` | Leaves saved settings intact. Deinit clears the live profiles. |
| `esp_wifi_restore()` while stopped | Clears the live settings and, if initialized with NVS, deletes CedarMAC's saved settings even when RAM is selected. The current storage selection stays in effect. |

The build without NVS returns `ESP_ERR_NOT_SUPPORTED` for flash storage.
Copying a stock `sdkconfig` with `CONFIG_ESP_WIFI_NVS_ENABLED=y` alone
keeps CedarMAC in RAM mode. The passive scan example also explicitly
disables storage at initialization.

The [storage adapter](../components/cedarmac/idf_nvs.c) uses the `wifi` key
in the `cedarmac` namespace. It never imports or erases stock Wi-Fi settings.
It uses [NVS purge mode](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/storage/nvs_flash.html#data-purging-and-security)
to clear overwritten and deleted values. This adds flash writes on changes.
Use RAM storage for frequent or temporary updates.
When switching drivers, [reprovision or migrate](idf-compatibility.md#stored-profiles)
any profiles stored in `nvs.net80211`.

Format 2 adds the station retry count and AP beacon, DTIM and group
renewal intervals to the 227-byte version 1 record. The new record is
233 bytes. Version 1 loads with zero extra retries, 100 TU, DTIM 1 and
hourly renewal on protected APs. The first change to a saved setting
writes version 2. Older firmware cannot read this newer format.

Only the configured channel in a profile persists. Temporary channel changes,
learned country restrictions, session keys, PMKSA caches, power-save settings
and runtime overrides such as `esp_wifi_disable_pmf_config()` stay in RAM.

A missing record starts with CedarMAC defaults. An inaccessible partition,
invalid record or failed save returns `ESP_ERR_WIFI_NVS`. A failed setter
leaves the active settings unchanged. If the stored format is incompatible,
use the original firmware to restore defaults or explicitly remove just
`cedarmac/wifi` with the NVS API. The driver never erases the partition.

#### Test with a disposable partition

Two USB-powered M5StickC Plus2 boards (ESP32-PICO-V3-02 revision 3.1,
8 MB flash) passed the [five-boot test](../tests/nvs_boot.c) using ESP-IDF v6.1.1. One
ran the full API and the other used `CONFIG_CEDARMAC_STA_ONLY=y`.
The repeated run included all-channel security sorting, two extra
attempts, and, for the full build, 300 TU, DTIM 3 and a 7,200-second
renewal interval. Each printed all four `NVS boot … complete` lines in order, followed by
`NVS PASS on boot 5`. These were software restarts. The test never
started Wi-Fi or required a real network.

The boards had a single 1 MiB factory application at `0x10000`. We
checked that 24 KiB at `0x3f0000` was unused and erased on each board.
We used a temporary partition table with the same factory and PHY
partitions and moved the test image's `nvs` partition to that empty
region. After the run we restored the original partition tables and
erased just the temporary region. The original NVS at `0x9000` stayed
untouched. Verify your own layout first. Flashing the test replaces
the application and the partition table. A previously used test
partition may skip steps, so require the complete sequence.

#### Test without a board

With [ESP-IDF QEMU](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/tools/qemu.html)
installed, repeat the five-boot test from the project root.
Use a fresh virtual flash image. The test never starts the radio.

```sh
idf.py -B build-nvs -D SDKCONFIG="$PWD/sdkconfig.nvs" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;tests/nvs.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/nvs_boot.c" build qemu
```

Look for `NVS PASS on boot 5` and exit with **Ctrl+A**, then **X**. Both the
full and station-only builds passed with ESP-IDF v6.1.1. The test checks
saved and temporary profiles, disabled NVS, reset and a separate application
key.

We also compared five virtual boots with Espressif's driver. Both drivers
kept the temporary profile active when switching back to flash and removed
the stored profile on restore from RAM mode. With empty storage, CedarMAC
defaults to station mode and HT20. The reference build started in AP mode
with the station width set to HT40.

### Ad-hoc networking

The [IBSS prototype and Linux test](ibss.md) connect devices directly
on a single channel. Enable `CONFIG_CEDARMAC_IBSS` and call
`cedarmac_ibss_start()` on a stopped station. This separate mode is
open and intended for isolated lab use. [Two ESP32s](ibss.md#two-esp32-boards)
exchanged pings in both startup orders. Linux interoperability is pending.

### Four-address station

The [Ethernet bridge](wds.md) lets registered wired clients keep their
MAC addresses behind one station. Enable `CONFIG_CEDARMAC_WDS` and call
`cedarmac_wds_configure()` before start in `WIFI_MODE_STA`. The station
retains its own IP stack for management.

On a [CedarMAC SoftAP](wds.md#configure-the-cedarmac-softap), also enable
`CONFIG_CEDARMAC_AP_WDS`. Call `cedarmac_ap_wds_configure()` after setting
the AP profile and before starting Wi-Fi. Two ESP32s passed [over-the-air
tests](wds.md#two-board-radio-test) with two lwIP clients. A physical
Ethernet adapter and third-party AP interoperability remain unverified.

### Sharing pairwise keys

Enable `CONFIG_CEDARMAC_KEY_SPLIT` in a Wi-Fi API build to divide ten
pairwise entries between SoftAP and ESP-NOW. The default is six for
ESP-NOW and four for SoftAP. Station keys and the two group key slots
per Wi-Fi role stay separate. The option increases the AP's client
and authenticator storage to support ten clients.

Choose the split at initialization or change it while stopped.

```c
wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
init.espnow_max_encrypt_num = 8;
ESP_ERROR_CHECK(esp_wifi_init(&init));

unsigned ap_keys, now_keys;
ESP_ERROR_CHECK(cedarmac_get_key_split(&ap_keys, &now_keys)); // 2 and 8
ESP_ERROR_CHECK(cedarmac_set_key_split(3));                   // 7 and 3
```

- The setter takes the ESP-NOW reservation, from 0 through 10. An
  encrypted peer needs both a key and a [peer table entry](espnow.md#peer-capacity).
  Clear peers only use table entries. An open AP uses no pairwise keys.
- Set `wifi_ap_config_t.max_connection` explicitly to accept more than
  four clients. Zero defaults to four, reduced to the available slots
  for a protected AP. An explicit protected limit that exceeds the
  allocation returns `ESP_ERR_INVALID_ARG`. Ten ESP-NOW keys leave no
  room for a protected primary AP.
- A [second SoftAP](softap.md#two-virtual-softap-networks) uses the
  station's pairwise entry for its first protected client. Further
  protected clients count against the shared AP allocation. The second
  limit defaults to one. Stop and call `cedarmac_ap_set_virtual(NULL)`
  before changing the split.
- Finish sends, call `esp_now_deinit()` if active and stop Wi-Fi before
  changing the split. A live change returns `ESP_ERR_WIFI_NOT_STOPPED`.
  Stop/start and `esp_wifi_restore()` preserve the reservation. Deinit
  releases it.

Host tests cover all eleven splits, ten simultaneous WPA2 clients and
traffic indications beyond AID 7. The [two-board test](#hardware-results)
checks reassigned entries with six, ten and nine ESP-NOW keys.

### Enhanced Open

Enable `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA=y` in the CedarMAC API build.
Use an empty password and both station settings below.

```c
wifi_config_t network = {
    .sta = {
        .ssid = "example-owe",
        .owe_enabled = true,
        .threshold.authmode = WIFI_AUTH_OWE,
    },
};
ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &network));
```

The station requests group 19, uses CCMP and requires protected management
frames. The hostap supplicant starts a fresh exchange on every connection.
The connection event and AP record both report `WIFI_AUTH_OWE`.

For a SoftAP, enable `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP=y` and set
`ap.authmode = WIFI_AUTH_OWE` with an empty password. The hostapd
authenticator uses group 19, CCMP and mandatory PMF. It generates
a fresh key for each association and reuses its response if the
association reply needs retransmission. Neither role caches OWE sessions.

[OWE](https://www.rfc-editor.org/rfc/rfc8110.html) encrypts the wireless
link without authenticating the identity of the AP. Keep application-layer
authentication such as HTTPS enabled.

The station profile joins only an OWE BSS. Select its SSID directly. An open
transition partner, an open threshold with `owe_enabled`, FT and a
password are unsupported. A build without the option rejects OWE profiles.
[Flash storage](#flash-storage) preserves the OWE-only selection.

### WPA3-Personal

Use `sta.threshold.authmode = WIFI_AUTH_WPA3_PSK` to require SAE on
the station. For SoftAP, set `ap.authmode = WIFI_AUTH_WPA3_PSK` for
SAE only or `WIFI_AUTH_WPA2_WPA3_PSK` to admit WPA2 clients as well.
Use a 1–63 byte password for WPA3 only or 8–63 bytes for mixed mode.
The mixed AP requires PMF for SAE and allows it for WPA2. Set
`ap.pmf_cfg.required` to require it for WPA2 too.

SAE uses group 19 (P-256), CCMP and mandatory PMF. The station selects
hash-to-element when advertised and otherwise uses hunting-and-pecking.
Set `sae_pwe_h2e` to `WPA3_SAE_PWE_HASH_TO_ELEMENT` or
`WPA3_SAE_PWE_HUNT_AND_PECK` to restrict the method. The default and
`WPA3_SAE_PWE_BOTH` permit both. The station answers anti-clogging token
requests. A failed SAE exchange does not trigger a PSK retry.
[FT-SAE](scan.md#ft-sae) is optional. SAE-PK, password identifiers,
extended-key SAE and RSN override are unsupported.

### SAE session caching

After a successful four-way handshake, CedarMAC keeps one PMKSA for the
station and up to four for SoftAP in RAM (ten with the optional key
split compiled in). Each expires one hour after the
original handshake. Reconnecting never extends that deadline. Replacing a
profile, stopping Wi-Fi or resetting the board clears the corresponding cache.

A returning station uses Open System authentication and includes its PMKID
in the association request. The AP checks the station address, key ID,
SAE and PMF. A matching session still needs a fresh four-way handshake
before data can flow. The station retries full SAE if the AP rejects
the cached key ID. The cache contains no traffic keys.

### Test a WPA3 station over USB

Use a trusted board and a direct cable. The [test application](../tests/wpa3_station.c)
starts in RAM-only mode and waits for a profile. This build ignores the
local profile headers. Check the port before replacing its firmware.

```sh
idf.py -B build-wpa3 -D SDKCONFIG="$PWD/sdkconfig.wpa3" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/wpa3_station.c" \
    -p /dev/ttyUSB0 -b 115200 flash
python tests/wpa3_station.py --port /dev/ttyUSB0
```

The [runner](../tests/wpa3_station.py) prompts privately for the SSID
and SAE password. The serial link carries them unencrypted. Keep other
serial monitors and logging tools closed. The default country plan
covers channels 1–11. For channel 12 or 13 where permitted, supply your
local two-letter code with `--country-code` and a preferred `--channel`.

Both joins require a WPA3 connection event, an AP record advertising
WPA3, a DHCP lease and ten replies from the local gateway. The app
disconnects and deinitializes Wi-Fi after the test. A reboot requires
fresh input.

### Protected management frames

WPA2 profiles negotiate PMF by default with a capable peer using CCMP
and BIP-CMAC-128. Set `sta.pmf_cfg.required` or `ap.pmf_cfg.required` to
reject a peer without that support. The deprecated `capable` input is
ignored. To opt out on WPA2, call `esp_wifi_disable_pmf_config(role)`
after configuring the role and before starting Wi-Fi. On a station, set
`disable_wpa3_compatible_mode = true` in the profile first. An active
protected link cannot be downgraded in place.

Pairwise protection covers disconnects, SA Queries and robust actions
including Block Ack, neighbor reports and BSS transitions. The station
also checks the integrity key and replay counter on broadcast management
frames. PMF does not authenticate ordinary discovery beacons.

If the timestamp in the AP's beacons runs backward, the AP has probably
restarted and lost its keys. With PMF the station starts an SA Query.
Without PMF it waits three seconds for data from the AP. If neither
succeeds it disconnects with reason 2, so the application can reconnect.

### Scans and joining

- Station scans accept active or passive mode, SSID and BSSID filters,
  a channel or 2.4 GHz channel bitmap, dwell times and `show_hidden`.
  The [country settings](#country-settings) control channel selection.
  The default scans 1–11 and allows explicit passive visits to 12 and 13.
- An active scan with an SSID sends that name over the air. For
  `esp_wifi_connect()` the default probe is a wildcard. Enable
  `CONFIG_CEDARMAC_DIRECTED_SCAN` to include the configured name when
  joining a hidden AP. A preferred channel is tried first, then the
  remaining allowed channels. A search with no match ends after one pass.
  `WIFI_FAST_SCAN` joins the first compatible AP. For
  [signal selection](scan.md#signal-selection), set `scan_method` to
  `WIFI_ALL_CHANNEL_SCAN` and `sort_method` to `WIFI_CONNECT_AP_BY_SIGNAL`.
  With `WIFI_CONNECT_AP_BY_SECURITY`, a compatible SAE offer ranks
  ahead of WPA2-PSK, then RSSI breaks ties. A BSSID pin and RSSI
  threshold apply during discovery and confirmation. Both scan modes
  accept `failure_retry_cnt` from 0 to 255. Fast scan retries the first
  compatible BSSID. All-channel scan applies the count to each ranked
  BSSID. See [candidate retries](scan.md#candidate-retries).
- `esp_wifi_set_scan_parameters()` sets the defaults for explicit
  scans and connection attempts. The active maximum defaults to 120 ms,
  the passive dwell to 360 ms. A nonzero active minimum lets a quiet
  channel finish early. A valid beacon or probe response extends the
  visit to the maximum even if the AP fails the profile filters. Pass
  `NULL` to restore the defaults when no scan or join is running.
- Successful scans post `WIFI_EVENT_SCAN_DONE` on the default loop,
  including blocking scans. Fetch results once, either on return or
  from the event handler. Cancellation wakes a blocked caller or sends
  a failed completion event for an asynchronous scan. Starting a valid
  replacement scan cancels the previous one after validation and
  allocation. A scan during a join returns `ESP_ERR_WIFI_STATE`.
- Results retain up to 32 distinct BSSIDs in descending RSSI order.
  A zero `max_scan_ap_num` selects that limit. Reading one record removes
  it. A bulk read releases the entire list even when the output is
  smaller. Clear unused results explicitly. A new scan or stop also
  releases them. Recognizing a network's security in scan results does
  not imply the station can join it.
- While connected, running an AP in combined mode or using ESP-NOW,
  select only the home channel for `esp_wifi_scan_start()`. The
  [roaming survey](scan.md#roaming) manages separate off-channel visits
  and leaves the application's scan result list intact.

### Multi-SSID scans

Enable `CONFIG_CEDARMAC_MULTI_SCAN` and include `cedarmac.h` to find up
to four networks in one pass. Mix visible and hidden networks as needed.

```c
const cedarmac_scan_ssid_t targets[] = {
    {.ssid = "lab"},
    {.ssid = "workshop"},
    {.ssid = "hidden-lab", .directed = true},
};
wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_ACTIVE};
esp_err_t err = cedarmac_scan_ssids_start(&scan, targets, 3, true);
```

Use the [standard result and cancellation APIs](#scans-and-joining).
Pass `NULL` for the default scan configuration or leave `scan.ssid`
unset. The driver copies the names before returning, even for nonblocking
scans. Use distinct, nonempty, NUL-terminated names of at most 32 bytes.

On each active channel, visible names share one wildcard probe. Each
`directed` name gets its own probe, which **reveals the name even when the
AP is absent**. All probes share the same dwell. A busy transmitter that
prevents sending the full set before the maximum fails the scan. Passive
visits send no probes and can only match names the AP advertises.

The [two-board test](#two-board-wi-fi-test) with `--case multi-scan`
puts the hidden AP last, checks its scan record, then joins and pings it.
The [standalone station](scan.md#saved-networks) can share one pass too.

### Connect from a scan result

With `CONFIG_CEDARMAC_SCAN_CONNECT` enabled, include `cedarmac.h` and
choose a BSSID from a completed station scan. You can set the station
profile before or after reading the results. For example, to allow a
two-second-old result and fall back to discovery on a cache miss, use

```c
wifi_ap_record_t ap;
esp_err_t err = esp_wifi_scan_get_ap_record(&ap);
if (err == ESP_OK) {
    err = cedarmac_connect_scanned(ap.bssid, 2000);
    if (err == ESP_ERR_NOT_FOUND) {
        err = esp_wifi_connect();
    }
}
esp_wifi_clear_ap_list();
```

An accepted request starts normal authentication on the chosen channel.
Wait for the usual connection and IP events. The AP can have moved or
stopped responding since the scan. Call `esp_wifi_connect()` explicitly
to try discovery again. For a live link use [roaming](#request-a-roam).

- Age is measured from reception. Choose 1–30,000 ms. A non-unicast
  address or an invalid age returns `ESP_ERR_INVALID_ARG`. An active
  scan, join, connection or conflicting radio operation returns
  `ESP_ERR_WIFI_STATE`.
- The driver checks its own announcement against the current profile
  including the SSID, BSSID pin, RSSI threshold, security, rates and
  allowed channel. Unavailable, expired or incompatible entries return
  `ESP_ERR_NOT_FOUND`. A hidden AP needs a named probe response. A
  one-time directed scan does not enable directed probes while roaming.
- `CONFIG_CEDARMAC_SCAN_CACHE_ENTRIES` covers the strongest results
  (default 4, range 1–16). Each can retain up to 768 bytes of frame data
  plus metadata on the heap. Oversized frames, missing channel information
  or low memory can leave an AP visible but unavailable for direct joining.
  Filter the scan by SSID or BSSID to narrow the set.
- Reading one or all results keeps the retained frames. Clear them with
  `esp_wifi_clear_ap_list()` **after** choosing an AP. Starting a new scan
  or connection, changing country rules or stopping Wi-Fi also discards
  them. The option defaults off.

The [paired test](#two-board-wi-fi-test) with `--case scan-connect` scans
for a hidden WPA2 AP, reads its record and checks the selected BSSID,
zero extra join dwells, DHCP and ping.

### Request a roam

Include [cedarmac.h](../components/cedarmac/include/cedarmac.h). In station mode use
`cedarmac_roam(NULL, 0)` to search the permitted channels for a
stronger AP. Use `cedarmac_roam(target_bssid, primary)` to request
a particular peer. Channel 0 searches all eligible channels. An
explicit BSSID bypasses the gain test but must still meet the
profile's signal floor, SSID and security policy. A profile pinned
to one BSSID, APSTA, an active scan or active ESP-NOW prevents roaming.

An accepted request runs asynchronously. Check
`cedarmac_roaming(&in_progress)`, then read `esp_wifi_sta_get_ap_info()`
to identify the resulting AP. A survey that finds no candidate emits
no disconnect event. During a move the station posts a disconnect with
`WIFI_REASON_ROAMING` followed by a connection event on success. Let the
driver finish this transition before issuing another connect request.
The network interface stays up across a successful move.

### Neighbor reports

For [802.11k neighbor reports](scan.md#80211k-neighbor-reports), set
`config.sta.rm_enabled = true` before joining and include `esp_rrm.h`.
Check `esp_rrm_is_rrm_supported_connection()` and call
`esp_rrm_send_neighbor_report_request()`. A return value of 0 means
the request was queued. A busy or unsupported request returns −1 and
an unconnected station returns −2. Only one request can be outstanding.

Register for `WIFI_EVENT_STA_NEIGHBOR_REP` before making the call.
The event contains a `wifi_event_neighbor_report_t`. Byte zero of
`n_report` is the dialog token. The remaining `report_len - 1` bytes
are the AP's information elements. Handle a null event pointer on
timeout or cancellation. The event loop owns the data. Internal
automatic queries are silent. This API reports neighbor-list support
independently of the AP's ability to request measurements.

An active SoftAP can advertise its own list with
`cedarmac_ap_set_neighbors(entries, count)`. The driver copies up to
eight [entries](../components/cedarmac/include/neighbor.h). Specify global operating class
81 for 20 MHz, or 83 or 84 for a 40 MHz neighbor. The AP only answers
associated, authorized clients. Pass `NULL, 0` to stop reporting. An AP
restart clears the list.

### Link and beacon measurements

Set `CONFIG_CEDARMAC_RRM_MEASUREMENTS=y` or its ESP-IDF alias
`CONFIG_ESP_WIFI_RRM_SUPPORT=y` on participating roles.
A station also needs `config.sta.rm_enabled = true` at
association. A SoftAP can request a report from an authorized client
that advertised the requested measurement. It needs no neighbor list.

Use `cedarmac_ap_measure(aid, type)` with the current association ID.
Poll `cedarmac_ap_get_measurement(aid, &result)` from an application
task. The [result](../components/cedarmac/include/cedarmac_measurement.h)
includes the dialog token and one of the following outcomes.

| Status suffix | Meaning |
| --- | --- |
| `PENDING` | Waiting for delivery or a matching response, up to two seconds |
| `READY` | A link or beacon report was received |
| `EMPTY` | The peer has no matching sample |
| `REFUSED` or `INCAPABLE` | The peer declined or does not implement this request |
| `TIMEOUT` | No matching response by the deadline |

The getter returns `ESP_ERR_NOT_FOUND` before the first request or after
the client leaves, a channel switch starts or the AP stops. A new request
replaces the previous result. A busy client, an inactive association or a
missing capability returns `ESP_ERR_WIFI_STATE` from the request. The AP
announces queued requests to sleeping clients in the TIM. Negotiated PMF
applies in both directions.

[Report types and timing](scan.md#80211k-measurements) describe how the
station obtains a sample. RCPI in the range 0 through 220 represents
`RCPI / 2.0 - 110` dBm, with 0 also representing weaker signals. A value
of 255 indicates an unavailable measurement. The CedarMAC station has no
RSNI estimate and returns 255 for that field.

### Multi-Band Operation

Enable `CONFIG_CEDARMAC_MBO=y` or its ESP-IDF alias
`CONFIG_ESP_WIFI_MBO_SUPPORT=y`. The original ESP32 has a single 2.4 GHz
radio. CedarMAC handles channel preferences, AP admission and BSS
transitions within this band. It advertises no cellular data capability.

On a station, set `config.sta.mbo_enabled = true` before joining.
This enables the RM and BTM profile flags. Leave `bssid_set` clear.
Use station mode for roaming. APSTA retains the shared channel and
does not negotiate station MBO. A secure link needs negotiated PMF.
An AP without MBO remains eligible for an ordinary connection.

Include `esp_mbo.h` and call `esp_mbo_update_non_pref_chan(list)` after
initialization. Allocate a `struct non_pref_chan_s` followed by
`non_pref_chan_num` entries of type `struct non_pref_chan`. Use operating
class 81, channels 1–13, and each channel at most once. The list is
copied. A null pointer or an empty list clears it. A valid update returns
0. Invalid input returns −1 and preserves the previous list. The profile
flag can be saved in NVS. The actual list is shared across station
profiles in RAM until reset or deinitialization.

| Preference | Effect on an AP's proposed candidates |
| --- | --- |
| 0 | Exclude this channel |
| 1 | Try after unlisted channels |
| 255 | Try before unlisted channels |

Use the SDK reason constants for unspecified, low RSSI, external or
internal interference. Within a preference class the AP's ranking still
applies. The AP cannot make a candidate with preference zero eligible by
giving it a high score. Normal profile, security and regulatory checks
still apply. A station includes the preferences at association and sends
a WNM notification on changes. Repeating an unchanged list sends nothing.
During a transition, a disassociation-imminent request with a retry delay
can temporarily exclude the current BSSID from reconnection.

On a running open or PMF-required SoftAP, call
`cedarmac_ap_set_mbo(CEDARMAC_MBO_ACCEPT)` before clients join. The
[admission policies](../components/cedarmac/include/cedarmac_mbo.h)
with `DISALLOW` advertise a reason and reject new associations without
dropping existing clients. Read a connected MBO client's last report
using `cedarmac_ap_get_mbo(aid, &peer)`. Check bit `1u << n` in
`peer.channels.reported` before reading `preference[n]` or `reason[n]`.
The token is zero for the initial association and nonzero for updates.
Disabling MBO or restarting the AP clears these reports. Neighbor
reports and BTM suggestions have their own enable calls.

### BSS transition management

A transition request suggests another BSSID to a client that already
has suitable credentials. For a new SSID that needs credentials, see
the [Wi-Fi Easy Connect findings](idf-compatibility.md#wi-fi-easy-connect)
and [planned provisioning roles](../TODO.md#wi-fi-easy-connect-milestones).

For [802.11v BSS transitions](scan.md#80211v-bss-transitions), use
station mode, set `config.sta.btm_enabled = true` and include
`esp_wnm.h`. Leave `bssid_set` clear. A pin and BTM together return
`ESP_ERR_NOT_SUPPORTED`. Combined AP/STA mode keeps its shared channel
and does not advertise station BTM support.

Check `esp_wnm_is_btm_supported_connection()`. Send a query with
`esp_wnm_send_bss_transition_mgmt_query(REASON_RSSI, NULL, 0)` or
wait for the AP to initiate a request. A successful return queues the
query. If the AP is silent, the station waits one second for an answer.
Use `cedarmac_roaming()` and the normal association events to follow a
move. A refusal leaves the current connection up.

The second query argument can supply up to eight space-separated
entries in the SDK's `neighbor=BSSID,info,class,channel,phy` format.
Use a colon-separated address and decimal or `0x` fields. The optional
sixth field supports a Candidate Preference subelement, for example
`0301ff`. Setting the last argument to 1 appends compatible entries
from unconsumed scan results for the same network up to 30 seconds old.
It leaves those results available to the caller.

For a SoftAP, set the neighbors first and call
`cedarmac_ap_set_btm(true)` before clients join. The AP can answer a
query or initiate a suggestion with `cedarmac_ap_request_transition(aid)`.
Check `cedarmac_ap_get_transition(aid, &result)` while the client is
associated. A nonzero `token` identifies the last request. When
`answered` is true, status 0 includes a target address and status 7
means no suitable candidate. The AP does not evict a client for
declining. For a sleeping client the AP sets the traffic indication in
the beacon and delivers the request after a PS-Poll or a wake-up.
Each client can have one pending request. Delivery must begin within
50 beacon intervals. Expiry, changing the neighbor list, disabling BTM
or starting a channel switch cancels an undelivered request and clears
its token. Clearing the neighbor list also disables BTM.

### Fast transitions

To negotiate [802.11r](scan.md#80211r-fast-bss-transitions), set
`config.sta.ft_enabled = true` on a WPA2 or WPA3 station profile before
`esp_wifi_set_config()`. Open and legacy WPA profiles reject this
option. An AP without FT still works. A compatible SAE offer uses
[FT-SAE](scan.md#ft-sae) with required PMF. The flag selects the
authentication method. Use the [roaming API](#request-a-roam),
signal-based roaming or BSS transition management to initiate a move.

For a stopped WPA2 or WPA3-only SoftAP, first call `esp_wifi_set_config(WIFI_IF_AP, &config)`.
Then pass the two domain bytes in their over-the-air order.

```c
const uint8_t domain[2] = {0x12, 0x34};
ESP_ERROR_CHECK(cedarmac_ap_set_mobility_domain(domain));
ESP_ERROR_CHECK(esp_wifi_start());
```

A WPA2 AP accepts PSK and FT-PSK. A WPA3-only AP accepts SAE and FT-SAE.
Mixed WPA2/WPA3 SoftAP profiles do not support a mobility domain.
A stop and restart with the same profile preserves the setting and
the WPA3 domain cache in RAM. Setting a domain again starts a fresh
cache. Pass `NULL` while stopped to disable FT. Replacing the AP profile,
restoring defaults or deinitializing the driver clears the domain.

Call `cedarmac_sta_get_ft_status(&status)` on the connected station
or `cedarmac_ap_get_ft_status(aid, &status)` for an online AP client.
Both return the current association's `cedarmac_ft_status_t` value.

| Status | Meaning |
| --- | --- |
| `CEDARMAC_FT_NONE` | Ordinary connection without FT |
| `CEDARMAC_FT_INITIAL` | FT-PSK or FT-SAE negotiated in the four-way handshake |
| `CEDARMAC_FT_HANDOFF` | Completed FT authentication and reassociation |

### Country settings

Call `esp_wifi_set_country_code(code, true)` after initialization with
the uppercase two-letter code for your location. The [SDK table](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/regulatory/esp_wifi_regulatory.c)
supplies the channel range and regulatory power limit. Use
`esp_wifi_set_country()` to narrow that range. The power field is read-only.
`esp_wifi_get_country_code()` writes exactly three bytes, including the
environment byte (space, I, O or X). Provide a fourth zero byte for a C string.

- **Automatic** mode listens passively above channel 11. An associated
  AP's valid Country element can narrow the local range and power limit.
  Disconnect restores the configured settings. Scan results alone never
  change the radio policy.
- **Manual** mode (`false`) keeps the local policy and allows active
  probes on all permitted channels. The radio supports channels 1–13.
  Channel 14 and rules requiring radar detection are unsupported.
- The default is `01`, automatic, channels 1–11. SoftAP omits the Country
  element for `01`. Other settings appear in beacons and probe responses.
- Settings survive stop/start. With [flash storage](#flash-storage) the
  configured local policy also survives a reboot. A change cannot
  invalidate a live link or interrupt a scan,
  join, channel switch, roam or ESP-NOW session. An idle radio outside
  the new range moves to its first channel.

### Dynamic carrier sense

Call `esp_wifi_set_dynamic_cs(true)` after starting a station. CedarMAC
uses the RSSI of validated beacons from its own AP. The receiver
threshold follows a smoothed RSSI with 15 dB of headroom, bounded
between −99 and −65 dBm. The first beacon sets the threshold and
subsequent updates run at most once per second.

Use `false` to restore normal sensitivity. A retune, link loss or three
seconds without a usable beacon also restores full sensitivity. The
setting defaults to off on each start. AP and APSTA accept the call
and keep normal sensitivity for their clients.

### Transmit power

After `esp_wifi_start()`, use `esp_wifi_set_max_tx_power(44)` to request
an 11 dBm ceiling. Requests use quarter-dBm units and must be in 8–84.
The driver applies the lower of the request, country limit and PHY build
limit. `esp_wifi_get_max_tx_power()` reads the calibrated PHY selection
in the same units. It may be below the request and vary across boots.
`wifi_country_t.max_tx_power` reports the country's limit in whole dBm.

The limit applies to both interfaces and survives stop/start in RAM.
Restoring defaults or reinitializing clears the request. Output depends
on the board, rate and calibration. A PHY readback is not an RF measurement.

### Raw 802.11 transmission

Use `esp_wifi_80211_tx(ifx, frame, length, true)` after starting Wi-Fi.
Supply a 24–1,500 byte frame without the FCS and use the interface's
own transmitter address. CedarMAC copies the bytes before returning.
One transmission can be outstanding. Wait for completion before
submitting another or changing channels.

- Accepted frames are beacons, probe requests and responses, action
  frames and non-QoS data. Use unprotected, unfragmented frames.
  The driver checks discovery channel fields and the BSSID of beacons
  and probe responses. Connected data must use the correct DS flags
  and peer address.
- Use system sequencing while connected or serving clients. On an idle
  interface, pass `false` to keep the supplied sequence number.
- Use `esp_wifi_config_80211_tx_rate` to set the rate per interface before
  start or while running. A change applies to the next submission. A frame
  already in flight keeps its original rate through completion.
  `esp_wifi_config_80211_tx` takes a mode and rate while stopped.
  See the [rates measured by a second ESP32](idf-behavior.md#transmit-rate-on-hardware).
  Supported rates are 11b/g and HT20 MCS 0–7 with either guard interval,
  subject to protocol and 11b settings. The default is 1 Mbps, or 6 Mbps
  with 11b off.
- Register a short callback with `esp_wifi_register_80211_tx_cb`. The
  frame and addresses are valid only during the callback. Keep the
  original length. As on the [reference ESP32](#two-board-radio-test),
  `data_len` holds the low eight bits of the body length after the
  24-byte header. Broadcast success confirms transmission only.
  For unicast, a failed completion can occur even when the
  [peer received the frame](idf-behavior.md#short-frame-confirmations).

### Off-channel requests

After Wi-Fi starts, request one temporary channel at a time.
`esp_wifi_get_channel()` follows the visit. `esp_wifi_get_home_channel()`
keeps the original channel. Both calls report the home channel again
after a successful return.

```c
wifi_roc_req_t visit = {
    .ifx = WIFI_IF_STA, .type = WIFI_ROC_REQ, .channel = 1,
    .sec_channel = WIFI_SECOND_CHAN_NONE, .wait_time_ms = 100,
};
ESP_ERROR_CHECK(esp_wifi_remain_on_channel(&visit));
```

- Save the returned `op_id`. To cancel, resubmit the same request with
  `WIFI_ROC_CANCEL`. Completion arrives through `done_cb` if specified,
  otherwise through `WIFI_EVENT_ROC_DONE`. Cancellation reports
  `WIFI_ROC_FAIL`. An optional `rx_cb` receives the action header,
  body without FCS, body length and actual channel on the radio task.
  Copy anything you need to keep. Set `allow_broadcast` for group
  frames with another BSSID. APSTA excludes that option.
- For `esp_wifi_action_tx_req()`, append a 1–1,476 byte action body
  to `wifi_action_tx_req_t`. Set `type = WIFI_OFFCHAN_TX_REQ`,
  `data_len`, interface, destination, channel and positive wait time.
  A zero BSSID selects the broadcast BSSID. The driver copies the
  request before returning. Set `no_ack` to skip the unicast ACK.
  `WIFI_EVENT_ACTION_TX_STATUS` reports TX completion and then duration
  completion, or failure. Cancel with `WIFI_OFFCHAN_TX_CANCEL` and
  the same request ID. In-flight frames finish before retuning.
- An idle station can visit any channel in its [country plan](#country-settings).
  A connected station requests AP buffering before leaving, limits
  visits away to 500 ms and signals wake on return. SoftAP and APSTA
  accept home-channel requests only. Use 20 MHz by default. A secondary
  channel requires an idle or connected HT40-capable station configured
  for 40 MHz, a different primary and both channels in the current plan.
- Joining, scanning, roaming, an active ESP-NOW session or a pending
  channel change can prevent admission. During a remain-on-channel
  visit use the same interface for raw action frames. Send from an
  application task after confirming the active channel. While ESP-NOW
  is active, use its [own channel requests](espnow.md#temporary-channels).

### Radio and events

- A station following its AP's [channel switch](scan.md#channel-switches)
  updates the home channel and AP record, then posts
  `WIFI_EVENT_HOME_CHANNEL_CHANGE`. It cancels an ongoing home-channel
  scan. A successful switch keeps the network interface up.
- In AP-only mode, include [cedarmac.h](../components/cedarmac/include/cedarmac.h) and call
  `cedarmac_ap_switch_channel(primary)` to move an active SoftAP to a
  different permitted channel. This CedarMAC extension schedules an
  announcement for `wifi_ap_config_t.csa_count` beacon intervals
  (default 3). Wait for `WIFI_EVENT_HOME_CHANNEL_CHANGE` and check the
  current channel on timeout. Stopping the AP cancels a pending move.
  While ESP-NOW is active or a move is pending the call returns
  `ESP_ERR_WIFI_STATE`. APSTA keeps a fixed home channel.
- The original ESP32 uses 2.4 GHz. Set an idle radio to an allowed channel at
  20 MHz. Supported protocol sets are b/g and, with HT enabled, b/g/n.
  The plural API also accepts the highest generation. To allow 40 MHz,
  enable `CONFIG_CEDARMAC_HT40` in station mode or
  [`CONFIG_CEDARMAC_AP_HT40`](softap.md#ht40) in AP mode.
  Select `WIFI_BW40` before start or enable the optional
  [40 MHz preference](idf-behavior.md#bandwidth-preference). An explicit
  `WIFI_BW20` setting takes precedence. In APSTA mode both roles stay
  on the configured AP channel at 20 MHz. By default,
  traffic stays on its own interface. Applications can enable
  [IPv4 routing and NAT](softap.md#ipv4-routing-and-nat) through lwIP. The separate
  [SoftAP client isolation policy](softap.md#client-isolation) applies
  only to traffic between clients of the same AP.
- To disable 802.11b transmission on a station or AP, call
  `esp_wifi_config_11b_rate(ifx, true)` after initialization and before
  starting Wi-Fi. Each role keeps its own setting across stop and start.
  Pass `false` while stopped to enable 11b again. Restoring defaults
  clears both settings. Changing a setting while running returns
  `ESP_ERR_WIFI_NOT_STOPPED`.
- Disabling 11b leaves the protocol mask and advertised receive rates
  intact. Active probes and AP management and group frames use 6 Mbps.
  The station selects an OFDM rate supported by the AP. Data retries
  stay within OFDM and negotiated HT rates. A station skips 11b-only
  networks, and the AP requires clients to support 6 Mbps. ESP-NOW
  uses its own per-peer rates.
- With modem sleep compiled in, the station starts with minimum power
  saving and a default listen interval of three beacons. Set the interval
  in `sta.listen_interval` before joining. The policy takes effect after
  DHCP. Scanning, AP operation, continuous ESP-NOW reception, monitor
  callbacks, CSI or an active wake lock keep the radio awake. Balance each
  `esp_wifi_force_wakeup_acquire()` with a release.
- [Scheduled ESP-NOW reception](espnow.md#scheduled-receive-windows)
  shares the station's wake timer. For a disconnected station, the
  [API defaults](../sdkconfig.api.defaults) enable modem sleep and
  `CONFIG_ESP_WIFI_STA_DISCONNECTED_PM_ENABLE`. Set
  `cfg.sta_disconnected_pm = false` before initialization to keep the
  receiver on while disconnected.
- With [automatic light sleep](sleep.md#automatic-light-sleep) enabled,
  `WIFI_PS_MIN_MODEM` and `WIFI_PS_MAX_MODEM` also allow CPU sleep when
  idle after DHCP. Use an `ESP_PM_NO_LIGHT_SLEEP` lock to keep the CPU
  awake while still allowing modem sleep. `WIFI_PS_NONE` keeps both awake.
- The inactivity defaults are 6 seconds for the station and 300 seconds
  for the AP. Set them while running, with minimums of 3 and 10 seconds
  respectively. The low-RSSI event fires once per threshold setting.
  AP probe request events are masked by default.
- The AP's TSF uses the local microsecond beacon clock. The station
  estimates its AP's TSF from the most recently accepted beacon and
  elapsed local time. It returns zero until synchronized or after
  disconnect. Reception and software scheduling can introduce error.
- Keep receive callbacks short. Synchronous driver commands from the
  radio task return `ESP_ERR_WIFI_WOULD_BLOCK`. Queue work to an
  application task. Wi-Fi event delivery is nonblocking and a full
  default event queue can drop notifications.

### Vendor information elements

Applications can add two [vendor elements](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html#_CPPv422esp_wifi_set_vendor_ieb21wifi_vendor_ie_type_t19wifi_vendor_ie_id_tPKv)
per frame type with `esp_wifi_set_vendor_ie()`. The station can send
them in probe and association requests. The AP can include them in
beacons, probe responses and association responses. Reassociation uses
the corresponding association slots. Each buffer starts with element
ID 221 and a length of 4–255, followed by a three-byte OUI, one type
byte and up to 251 bytes of application data.

The driver copies the full element before returning. Clear an occupied
slot with `enable=false` before replacing it. A frame already queued
for transmission can still carry the previous value. **Elements are
public even with WPA2.** Keep credentials and private identifiers out
of them.

Use `esp_wifi_set_vendor_ie_cb()` to receive individual elements,
including standard vendor extensions such as WMM. Check the OUI,
type and length before interpreting application data. The callback
runs on the radio task and borrows the source address and element
until it returns. Copy any needed bytes and queue longer work.
Pass a null callback to unregister. Stop preserves slots and the
callback. Restore and deinit release both.

### Diagnostics

Use `esp_wifi_statis_dump()` with one or more of the
[SDK statistics masks](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html).
The Wi-Fi task takes one snapshot. The caller prints it to standard output
after releasing the driver mutex. It contains no network names, addresses
or keys. The text and counters are specific to CedarMAC. Unknown mask
bits are ignored. `WIFI_STATIS_ALL` selects all five lines.

| Mask | Snapshot |
| --- | --- |
| `WIFI_STATIS_BUFFER` | RX pool, queue depths and drops, station waits, ESP-NETIF drops, reorder skips and allocation failures. |
| `WIFI_STATIS_RXTX` | Station RX, TX, retries, deliveries, aggregate RX, HT and Block ACK confirmations. AP RX, TX completions including retries, and beacon submissions. |
| `WIFI_STATIS_HW` | Current channel, secondary channel code, busy station and AP queues, invalid RX completions and multi-descriptor receptions. |
| `WIFI_STATIS_DIAG` | Station failures, collisions and timeouts, AP failures and discards. |
| `WIFI_STATIS_PS` | Requested and effective policy, wake locks, naps, buffered unicast indications, missed beacons, total and longest PHY-off times in microseconds, optional [U-APSD counters](sleep.md#u-apsd). |

The station [counts](../components/cedarmac/power_save.c) a buffered
indication when a beacon's Traffic Indication Map (TIM) shows pending
unicast for the station in power save. One indication can cover many
packets. Check delivery separately at the application.

`wake_failed` counts failed submissions or missing confirmations of
the Null Data frame that clears the Power Management bit.
`tim_retries` counts the subset that scheduled an
[early retry for buffered unicast](sleep.md#packet-delivery). A
scheduled retry alone does not confirm that the AP received it.

The buffer report distinguishes a full queue from an allocation failure.
`sta_waits` counts blocked station enqueues and `sta_wait_timeouts` counts
those that expired. `sta_wait_peak_us` is the longest such wait, successful
or expired. `sta_nomem` counts failed Ethernet TX copies. `netif_nomem`
counts station RX submissions where ESP-NETIF returned
`ESP_ERR_NO_MEM`. These counters reset when opening the station port.

The traffic report's `tx_amsdu` counts [paired station submissions](ht.md#transmit-a-msdus)
since association. Each pair counts once regardless of retries.
For [transmit Block ACK](ht.md#multiple-transmit-agreements),
`tx_ba_active` and `tx_ba_confirmed` are bit masks. Bit *n* identifies
TID *n*. The first mask reflects current agreements. The second records
which TIDs have confirmed at least one aggregate member since association.
For [receive agreements](ht.md#two-receive-agreements), `rx_ba_active`
marks the currently negotiated TIDs. `rx_ba_received` marks those with
delivered A-MPDU members since association. Reorder counters sum
the current windows. The station's `reassembled` counter counts complete
[fragmented unicast packets](ht.md#fragmentation-and-reassembly) delivered
to Ethernet since station setup. It stays zero with reassembly off.

The receive window counts holes in sequence space, including traffic
other than the test frames. Of `rx_skipped` positions, `rx_skip_bar`
counts those passed at the AP's Block ACK request and `rx_skip_timeout`
those passed at the reorder deadline. The remainder comes from
subsequent frames beyond the far edge of the window.

Compare snapshots within one association. The station's HT, aggregation,
ESP-NETIF drop and sleep counters restart on joining. The reorder counters
belong to the current Block ACK window. General RX and TX totals cover
the current Wi-Fi start. See the [paired burst test](sleep.md#paired-ht20-burst-test). With Wi-Fi stopped the driver reports
its configured policy and zero hardware and traffic counters. These
statistics exclude the separate ESP-NOW queue. Optional [per-peer
counters](#per-peer-delivery-counters) cover both ESP-NOW and SoftAP.

The [reference API](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html)
defines `esp_wifi_clear_fast_connect()` as a no-op in this release.
CedarMAC returns success and keeps the active link, configured channel,
profile and [SAE session](#sae-session-caching). Stop Wi-Fi or replace
the profile to clear the saved session.

### Station incident recorder

Enable `CONFIG_CEDARMAC_STA_RECORDER` in an ESP-IDF API build. The
recorder keeps recent station activity in RAM. It saves timestamps,
join numbers, event flags and counters. It stores no packet contents,
addresses, network names or keys. It starts in rolling mode. To keep
the lead-up to a failure, arm it after Wi-Fi initialization.

```c
#include "cedarmac.h"

esp_err_t arm_diagnostics(void)
{
    return cedarmac_sta_recorder_arm(CEDARMAC_RECORD_NETIF_DROP |
                                      CEDARMAC_RECORD_WAIT_TIMEOUT |
                                      CEDARMAC_RECORD_DISCONNECTED);
}

static cedarmac_sta_record_t recent[8];
static cedarmac_sta_history_t history;

esp_err_t read_diagnostics(void)
{
    return cedarmac_sta_recorder_read(recent, 8, &history);
}
```

The first sample matching any selected bit freezes the ring **including
the triggering entry**. Arming again clears the history and establishes
a new baseline. Use a zero mask for rolling history. A manual disconnect
also triggers `CEDARMAC_RECORD_DISCONNECTED`. Check `reason` for the
Wi-Fi disconnect reason. A fresh connection attempt or roam increments
`join`, even when association fails.

Read from application task context. A read copies the newest entries
in chronological order and leaves the history intact. `history.copied`
gives the number written, `available` gives the total still in RAM and
`overwritten` counts entries replaced since arming. Use `NULL, 0` for
status alone. Stop retains the records. Restore and deinit clear them.

The [record layout and event masks](../components/cedarmac/include/cedarmac_recorder.h)
distinguish a queue wait from an expired wait, a missing TX confirmation
from an ESP-NETIF drop, and a receive gap from a missed beacon. Activity
counters are changes over a sampling interval. `no_memory` combines
station TX allocation failures, receive window and Ethernet frame
allocation failures, and ESP-NETIF memory errors. Queue depth, channel
and effective power policy are instantaneous. Peak wait covers the
current station port lifetime.
A failed TX count alone cannot establish that the peer missed the frame.

The radio task samples on its first ordinary wake after 100 ms and on
join, connection and disconnect. Quiet samples consume no slots. A nap
can extend the interval. The recorder never schedules an extra wake.
Counters that reset with a receive agreement can lose changes between
samples. Use `CONFIG_CEDARMAC_STA_RECORDS` to choose 8–128 entries at
80 bytes each. The default 32-entry ring and its state occupied 2,808
bytes on the test ESP32.

Run the [paired application](#two-board-wi-fi-test) with `--case recorder`
to check two joins, retention through stop and rearming. Add `--history`
to `--case ht-burst`, `ble-burst`, `classic-burst` or the
[Linux AP runner](sleep.md#linux-ap-burst-test) to freeze on the first
unconfirmed TX, queue drop, ESP-NETIF drop, allocation failure or skipped
receive position in each trial. The runner prints up to four samples
ending with the trigger. All delivery checks still apply.

On two M5StickC Plus2 boards, both disconnects retained 13 entries and
the paired burst delivered all 480 replies. A Linux AP run returned
4,800/4,800 replies. During the first trial, the recorder froze on one
unconfirmed transmission even though all 1,200 echoes came back. In the
last trial the 32-entry ring replaced 164 older samples without freezing.

### Live link quality

Enable `CONFIG_CEDARMAC_LINK_QUALITY` in an API build and include
`cedarmac.h`. Use `cedarmac_sta_get_link_quality(&q)` after station
connection. For a SoftAP, get the client's association ID with
`esp_wifi_ap_get_sta_aid()` and call `cedarmac_ap_get_link_quality(aid, &q)`.
The client must have finished joining. CSI and promiscuous mode can
stay off during these measurements.

```c
cedarmac_link_quality_t q;
if (cedarmac_sta_get_link_quality(&q) == ESP_OK && q.tx.time_us && q.rx.time_us) {
    printf("TX %u, RX %u kbit/s\n", q.tx.rate_100kbps * 100u, q.rx.rate_100kbps * 100u);
}
```

- `tx` records the last acknowledged unicast data rate, including fallback.
  `rx` records the last accepted unicast data rate. Both describe the PHY.
  Application throughput also depends on contention and overhead. For HT,
  read `mcs`, `wide` (40 MHz) and `short_gi`. A zero timestamp means the
  sample is unavailable. Compare timestamps in microseconds with
  `esp_timer_get_time()` to filter stale readings.
- `rssi_dbm` comes from the station AP record or the AP client list.
  `noise_floor_dbm` is the latest shared PHY measurement on the home
  channel. Check `noise_time_us` first. A channel change invalidates it.
  Sampling follows the existing radio schedule.
- `rx_frames`, `tx_acked`, `tx_failed` and `tx_retries` count unicast
  data MPDUs. Each Block ACK member counts separately. Retries count
  additional attempts when a frame finishes. To estimate the fraction
  of transmissions that ended without an ACK, divide the change in
  `tx_failed` by the change in `tx_acked + tx_failed` over a nonempty
  interval. A missing ACK cannot establish whether the peer received
  the frame. The counters exclude management traffic and queue drops.
- Compare `association` before subtracting two snapshots within one
  Wi-Fi start. Reconnecting resets counters and rate samples. A disconnected
  station returns `ESP_ERR_WIFI_NOT_CONNECT`. An offline client returns
  `ESP_ERR_NOT_FOUND`.

The option defaults off. For the [paired test](#two-board-wi-fi-test),
`--case quality` checks rates and noise after pings in each role, verifies
that the old snapshot becomes inaccessible and repeats after reconnect.

### Per-peer delivery counters

Enable either option in **Component config → CedarMAC Wi-Fi**. Include
`cedarmac.h`. Both options default off. The snapshot contains counts
and state only. Each 32-bit count wraps independently.

| Option | Call | Lifetime |
| --- | --- | --- |
| `CONFIG_CEDARMAC_ESPNOW_STATS` | `cedarmac_now_get_peer_stats(peer, &s)` with `cedarmac_now_stats_t s` | Registration through deletion, including peer edits. |
| `CONFIG_CEDARMAC_AP_STATS` | `cedarmac_ap_get_peer_stats(aid, &s)` with `cedarmac_ap_stats_t s` | Current online association in the Wi-Fi API. Get the AID with `esp_wifi_ap_get_sta_aid()`. |

**ESP-NOW.** Each destination in a send-to-all request counts separately.
`depth` includes the in-flight message. Read the snapshot from the send
callback to see its final result. `accepted` equals `depth` plus the sum
of `acked`, `broadcast_sent`, `failed`, `expired`, `cancelled`,
`channel_changed` and `tx_errors`. Attempts and retries update at
completion. `callbacks` counts dispatches to the ESP-IDF send callback.
`queue_full` and `no_memory` count failed admissions. Internal recovery
messages are excluded. Wait for an empty queue before deinitializing.
At 20 entries the example reserves an extra 1,120 bytes for peer counters.

**SoftAP.** Check `asleep`, `buffered`, `depth` and `peak` for a
sleeping client. `tim_beacons` counts beacons submitted to DMA with
the client's traffic indication bit set. It cannot establish reception.
`polls` counts valid PS-Polls and `poll_releases` counts unicast payloads
released in response. Queue depth excludes the in-flight frame.
`deferred` counts backpressure events on an awake client's full queue.
`dropped_full` counts drops on a sleeping client's full queue or a
forwarded frame that cannot wait for queue space. `source_left` counts
buffered frames discarded when the forwarding source disconnects.
`no_memory` counts allocation failures. `attempts` and `retries`
count DMA submissions. `acked`, `failed` and `tx_errors` distinguish
ACKs, failed radio completions and local preparation or launch failures.
Compare `association` before subtracting two snapshots for the same AID.
The sequence restarts when the AP is recreated. `group_generation` is
shared across all clients of this AP. It advances on each new group
key install and is zero on an open AP. Compare it across a departure
or [periodic renewal](softap.md#two-client-test) without reading key data.

With [fragment reassembly](ht.md#fragmentation-and-reassembly), each
client's `reassembled` counter records complete packets delivered to
Ethernet during that association.

With [SoftAP RX A-MPDU](softap.md#receiving-a-mpdus), `rx_ampdu` counts
aggregate members delivered to Ethernet during this association.
`rx_ba_active` marks the current receive agreements and `rx_ba_received`
marks priorities with at least one delivered member. Bit *n* represents
TID *n*. Closing one agreement clears its active bit and retains its
delivery history until the client leaves.

With [SoftAP TX A-MPDU](softap.md#sending-a-mpdus), `tx_ba_active`
and `tx_ba_confirmed` report the active and confirmed downlink TIDs.
`tx_ampdu` counts members sent in pairs and `tx_ba_acked` counts those
confirmed by the corresponding Block ACKs. A pair is one DMA attempt.
The AP records a complete acknowledgement only when both bits are set.
Individual retries have their own attempts and completions.

### IPv4 startup traffic

The API example increases `CONFIG_CEDARMAC_ARP_QUEUE_LEN` from 3 to
16 packets per unresolved neighbor on all lwIP interfaces. This lets
a burst of replies wait for ARP just after DHCP. It can hold more
packet memory until resolution or timeout. Other build profiles keep
the SDK queue length.

For a stock Wi-Fi comparison, set `CONFIG_CEDARMAC_PEER_ARP_QUEUE_LEN`
in the reference project's Wi-Fi test. It defaults to 3. The
[existing AP test](sleep.md#existing-wpa2-ap-burst-test) sets it to 16
so the initial six replies can queue while the station learns the
wired sender's MAC address. This setting affects lwIP in the test image.

On OpenWrt channel 1 with Bluetooth off, three stock ESP-IDF v6.1.1
boots at each queue length used `--count 12 --listen-interval 8`.
The first trial after DHCP returned 9/12 on every boot at length 3.
The same sequences (3, 4 and 5, numbered from zero) went missing each
time. At length 16, all three opening trials returned 12/12. These
numbers cover the opening trial only. Later losses and gateway ping
failures are separate checks.

## API inventory

The [coverage check](../tests/idf_api_check.py) preprocesses the installed
SDK header with the build's flags and checks the definitions in CedarMAC's
component archive before unused functions are removed. The count covers
function names. It does not measure support for every parameter, return
code or event. The default ESP-NETIF helpers, `WIFI_EVENT` and
[ESP-NOW](espnow.md) are separate from this count. The check verifies
all 22 functions in `esp_now.h` and the [neighbor report](#neighbor-reports)
and [BSS transition](#bss-transition-management) functions in `esp_rrm.h`
and `esp_wnm.h` independently.

For optional settings and other headers, [run the expanded link check](idf-compatibility.md#how-the-checks-were-run).
The [CSV](../tests/idf_compat/esp32.csv) lists the declaration and link
results for each driver across 18 headers.

| Area | Implemented functions |
| --- | --- |
| Driver and storage | `esp_wifi_init`, `esp_wifi_deinit`, `esp_wifi_start`, `esp_wifi_stop`, `esp_wifi_restore`, `esp_wifi_set_mode`, `esp_wifi_get_mode`, `esp_wifi_set_storage` |
| Profiles and connections | `esp_wifi_connect`, `esp_wifi_disconnect`, `esp_wifi_set_config`, `esp_wifi_get_config`, `esp_wifi_set_mac`, `esp_wifi_get_mac` |
| [Protected management frames](#protected-management-frames) | `esp_wifi_disable_pmf_config` |
| Power and inactivity | `esp_wifi_set_ps`, `esp_wifi_get_ps`, `esp_wifi_force_wakeup_acquire`, `esp_wifi_force_wakeup_release`, `esp_wifi_set_inactive_time`, `esp_wifi_get_inactive_time` |
| [ESP-NOW interval](espnow.md#scheduled-receive-windows) | `esp_wifi_connectionless_module_set_wake_interval` |
| Band and channel | `esp_wifi_set_band`, `esp_wifi_get_band`, `esp_wifi_set_band_mode`, `esp_wifi_get_band_mode`, `esp_wifi_set_channel`, `esp_wifi_get_channel`, `esp_wifi_get_home_channel`, `esp_wifi_get_tsf_time` |
| [Country](#country-settings) | `esp_wifi_set_country`, `esp_wifi_get_country`, `esp_wifi_set_country_code`, `esp_wifi_get_country_code` |
| [Transmit power](#transmit-power) | `esp_wifi_set_max_tx_power`, `esp_wifi_get_max_tx_power` |
| [Carrier sense](#dynamic-carrier-sense) | `esp_wifi_set_dynamic_cs` |
| Fine timing measurement (compatibility only) | `esp_wifi_ftm_initiate_session`, `esp_wifi_ftm_end_session`, `esp_wifi_ftm_get_report`, `esp_wifi_ftm_resp_set_offset` |
| [Raw frames](#raw-80211-transmission) | `esp_wifi_80211_tx`, `esp_wifi_register_80211_tx_cb`, `esp_wifi_config_80211_tx`, `esp_wifi_config_80211_tx_rate` |
| [Temporary channel](#off-channel-requests) | `esp_wifi_remain_on_channel`, `esp_wifi_action_tx_req` |
| Protocols, rates and width | `esp_wifi_set_protocol`, `esp_wifi_get_protocol`, `esp_wifi_set_protocols`, `esp_wifi_get_protocols`, `esp_wifi_config_11b_rate`, `esp_wifi_set_bandwidth`, `esp_wifi_get_bandwidth`, `esp_wifi_set_bandwidths`, `esp_wifi_get_bandwidths` |
| Event filters | `esp_wifi_set_event_mask`, `esp_wifi_get_event_mask` |
| [Diagnostics and compatibility](#diagnostics) | `esp_wifi_statis_dump`, `esp_wifi_clear_fast_connect` (SDK no-op) |
| [Vendor elements](#vendor-information-elements) | `esp_wifi_set_vendor_ie`, `esp_wifi_set_vendor_ie_cb` |
| Station queries | `esp_wifi_sta_get_ap_info`, `esp_wifi_sta_get_aid`, `esp_wifi_sta_get_rssi`, `esp_wifi_set_rssi_threshold`, `esp_wifi_sta_get_negotiated_phymode` |
| SoftAP clients | `esp_wifi_ap_get_sta_list`, `esp_wifi_ap_get_sta_aid`, `esp_wifi_deauth_sta` |
| Scanning | `esp_wifi_scan_start`, `esp_wifi_scan_stop`, `esp_wifi_set_scan_parameters`, `esp_wifi_get_scan_parameters`, `esp_wifi_scan_get_ap_num`, `esp_wifi_clear_ap_list`, `esp_wifi_scan_get_ap_records`, `esp_wifi_scan_get_ap_record` |
| [Monitor](monitor.md) | `esp_wifi_set_promiscuous_rx_cb`, `esp_wifi_set_promiscuous`, `esp_wifi_get_promiscuous`, `esp_wifi_set_promiscuous_filter`, `esp_wifi_get_promiscuous_filter`, `esp_wifi_set_promiscuous_ctrl_filter`, `esp_wifi_get_promiscuous_ctrl_filter` |
| [CSI](csi.md) | `esp_wifi_set_csi_rx_cb`, `esp_wifi_set_csi_config`, `esp_wifi_get_csi_config`, `esp_wifi_set_csi` |

### Fine timing measurement

The original ESP32 is absent from Espressif's
[supported FTM targets](https://github.com/espressif/esp-idf/blob/v6.1.1/examples/wifi/ftm/README.md).
CedarMAC follows the return values observed on ESP-IDF v6.1.1.
All four calls require initialized, started Wi-Fi. Session initiation
with a configuration and the responder offset setter return
`ESP_ERR_NOT_SUPPORTED`. Ending a session succeeds. Reading a report
with a non-null buffer succeeds and leaves the buffer unchanged.
A null configuration or report returns `ESP_ERR_INVALID_ARG`.
No measurements or `WIFI_EVENT_FTM_REPORT` events are produced.

## Remaining gaps

No declarations are missing from `esp_wifi.h` in the baseline build.
The [expanded comparison](idf-compatibility.md#conditional-wi-fi-calls)
found two additional stock calls for coexistence power management and
beacon sampling. Other headers have [separate gaps](idf-compatibility.md#link-coverage),
including Enterprise, WPS, DPP and lower-level network interface helpers.
Some [profile settings](idf-compatibility.md#configuration-checks) return
`ESP_ERR_NOT_SUPPORTED`. OWE transition mode remains unsupported.
[Flash storage](#flash-storage) requires an explicit build option.

The [ESP-IDF behavior comparison](idf-behavior.md) checks return codes,
selected output fields and callback order against the stock driver.
Select the mode explicitly before start and wait for both stop events
in APSTA. The station stop event precedes the AP stop event. A successful
home channel change reports the previous and new channel. This history
survives Wi-Fi deinitialization and restore within one boot. CedarMAC skips
the event on a same-channel restart and during temporary scan visits.
Wait for `WIFI_EVENT_AP_START` to detect SoftAP startup. Applications
that rely on ESP-IDF's intermediate SoftAP channel events can enable
[`CONFIG_CEDARMAC_IDF_AP_START_EVENTS`](idf-behavior.md#softap-startup-notifications).

## Two-board radio test

The [test firmware](../tests/radio_api.c) exchanges fixed payloads
between two original ESP32s without network credentials. Check both
USB ports first. Flashing replaces both applications.
On M5StickCs with the M5 Serial Converter, use [`-b 1500000` for flashing](guide.md#build-and-run).
The runner connects at 115200 baud.

```sh
idf.py -B build-radio -D SDKCONFIG="$PWD/sdkconfig.radio" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/radio_api.c" \
    -p /dev/ttyUSB0 -b 115200 flash
idf.py -C tests/espnow_peer -B "$PWD/build-radio-stock" \
    -D SDKCONFIG="$PWD/sdkconfig.radio-stock" \
    -D SDKCONFIG_DEFAULTS="$PWD/tests/espnow_peer/sdkconfig.defaults" \
    -D CEDARMAC_PEER_RADIO_TEST=ON -p /dev/ttyUSB1 -b 115200 flash
python tests/radio_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1
```

The [runner](../tests/radio_pair.py) compares the callback against
the other board's received bytes, rate, channel and sequence number.
It checks 32-byte unicast actions, 1,500-byte broadcast actions and
256-byte data frames at 1 Mbps, 6 Mbps, MCS2 long GI and MCS3 short GI.
Run `--case raw` for those frames, or `--case rates` to compare the
[two rate setters before start, while running and after restart](idf-behavior.md#transmit-rate-on-hardware).
The latter uses an idle sender and compares each 256-byte unicast
transmission with the other board's measurement.

Run `--case visit` for the off-channel checks. The test
compares a 500 ms stay on channel 6 with home channel 1, receives
unicast and broadcast actions, checks replies, cancellation and
completion events and repeats with the boards reversed.

The optional `--case confirmations --channel 6` checks 144 unicast
frames per direction. Choose channel 1, 6 or 11. It validates the
payload and radio metadata before counting unconfirmed transmissions
by length. Missing confirmations fail the test after both directions
have run. The default run includes only `raw`, `rates` and `visit`.

To compare senders on the same physical board, flash the stock radio
image on both ports and run `--case confirmations-idf`. Keep the other
options and board positions fixed. The first port is still `--cedar`.
The report calls it `idf-first` and the second port `idf-reference`.
Compare the `cedar` rows of the mixed pair with `idf-first` in the
control. Both use the same stock receiver on the reference port.

Add `--report run.csv` to create a new file with one row per submission
in both directions. It records the time from the TX call to its final
callback, the first copy's RSSI and noise floor, and how many verified
copies the peer observed, including how many carried the Retry flag.
The host waits 20 ms after reading the callback and first copy before
collecting extra copies. A full receive queue invalidates the count.
The CSV contains no addresses or payloads.

With a report, `--cedar-power` and `--reference-power` can independently
request lower limits of 8, 32 or 48 quarter-dBm units. Omit both to
leave the defaults in place. The CSV gives each driver's readback in
the same units. These limits are not measured output power. See the
[channel comparison](idf-behavior.md#short-frame-confirmations).

## Two-board Wi-Fi test

Use two original ESP32 boards with 4 MB flash and distinct USB ports.
Verify both targets with `python -m serial.tools.list_ports -v` before
flashing. The following commands replace the firmware on both boards.
The [same application](../tests/wifi_pair.c) runs on CedarMAC and the
separate ESP-IDF reference project. The usual channel is 6. The
[HT20 burst cases](sleep.md#paired-ht20-burst-test) also support
channels 1 and 11.
To use one board with a private router, follow the
[existing AP test](sleep.md#existing-wpa2-ap-burst-test). It uses a
separate opt-in build with RAM-only station profiles.
For [automatic light sleep](sleep.md#two-board-sleep-test), use the
profiling configuration for the station instead.

For a [station-only build](integration.md#station-only-build), replace
`sdkconfig.pair.defaults` with `tests/sdkconfig.pair-sta.defaults` on
the CedarMAC side. Start with a fresh build directory and sdkconfig.
Choose a station case such as [HT20 bursts](sleep.md#paired-ht20-burst-test)
or [Classic Bluetooth](integration.md#optional-classic-scheduler).
Cases that use the CedarMAC SoftAP, ESP-NOW or off-channel requests
need the full build.

```sh
cedarmac_pair_build() {
    idf.py -B build-pair -D SDKCONFIG="$PWD/sdkconfig.pair" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.pair.defaults" \
        -D CEDARMAC_IDF_APP="$PWD/tests/wifi_pair.c" "$@"
}
cedarmac_reference_build() {
    idf.py -C tests/espnow_peer -B "$PWD/build-pair-stock" \
        -D SDKCONFIG="$PWD/sdkconfig.pair-stock" \
        -D SDKCONFIG_DEFAULTS="$PWD/tests/espnow_peer/sdkconfig.defaults;$PWD/tests/espnow_peer/sdkconfig.roaming.defaults" \
        -D CEDARMAC_PEER_WIFI_TEST=ON "$@"
}
cedarmac_pair_build build
cedarmac_reference_build build
cedarmac_pair_build -p /dev/ttyUSB0 -b 115200 flash
cedarmac_reference_build -p /dev/ttyUSB1 -b 115200 flash
python tests/wifi_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1
python tests/wifi_pair.py --case ap-start-events
python tests/wifi_pair.py --case hidden-ap
python tests/wifi_pair.py --case vendor
python tests/wifi_pair.py --case stats
python tests/wifi_pair.py --case netif
python tests/wifi_pair.py --case quality
python tests/wifi_pair.py --case peer-stats
python tests/wifi_pair.py --case ap-timing
python tests/wifi_pair.py --case key-split
python tests/wifi_pair.py --case multi-scan
python tests/wifi_pair.py --case scan-connect
python tests/wifi_pair.py --case ofdm
python tests/wifi_pair.py --case power
python tests/wifi_pair.py --case carrier
python tests/wifi_pair.py --case pmf
python tests/wifi_pair.py --case wpa3
python tests/wifi_pair.py --case wpa3-cache
python tests/wifi_pair.py --case wpa3-stress
python tests/wifi_pair.py --case wake
python tests/wifi_pair.py --case wake-idf
python tests/wifi_pair.py --case offchannel
python tests/wifi_pair.py --case offchannel-repeat
python tests/wifi_pair.py --case disconnect
python tests/wifi_pair.py --case strongest
python tests/wifi_pair.py --case fast-retry
python tests/wifi_pair.py --case csa
python tests/wifi_pair.py --case rrm-idf
python tests/wifi_pair.py --case btm-idf
python tests/wifi_pair.py --case ft-idf
python tests/wifi_pair.py --case ft-stress
```

The `peer-stats` case puts the reference station in maximum modem sleep.
CedarMAC sends five pings, checks [SoftAP counters](#per-peer-delivery-counters)
and requires a new association with fresh counters on reconnect.

The `key-split` case checks [shared key slots](#sharing-pairwise-keys)
with six, ten and nine ESP-NOW entries. One real peer uses the last
entry in each round. The remaining entries hold unused local test
addresses. The boards exchange encrypted ESP-NOW messages before and
after Wi-Fi pings. Wi-Fi stops between rounds. The test passes temporary
keys over both serial links. Use trusted USB cables and keep logs private.

For the country test, set `COUNTRY` to your local two-letter code. Run
`python tests/wifi_pair.py --case country --country-code "$COUNTRY"`.
Both boards use channel 6. They exchange roles to check the scan record,
automatic policy after association, DHCP, ping and reset on disconnect.

The `pmf` case requires management protection on both roles. Each station
joins twice, obtains DHCP and exchanges pings in both directions. The
station disconnects first. After reconnecting, the AP ends the link.

The `owe` case uses the same two departures in both directions.
Enable `CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA=y` and
`CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP=y` on both boards, or run
`owe-station` or `owe-ap` for just the corresponding CedarMAC role.
Two M5StickC Plus2 boards running ESP-IDF 6.1.1 verified all four joins,
the negotiated mode, the AP record, DHCP and ten pings per join against
the stock implementation. The host test connects two stations and
checks protected traffic and group key renewal when one leaves.

The `wpa3` case checks both SAE methods and WPA2/WPA3 transition mode
in both directions. Each station also joins a mixed AP with PMF
disabled on its WPA2 profile. The CedarMAC station separately tests a
precomputed WPA2 key. The CedarMAC AP checks the stock station's initial
SAE exchange and its cached reconnect.
Use `wpa3-station` or `wpa3-ap` for one role. The `wpa3-cache` case
checks a fresh exchange, resumption and a new exchange after the
reference AP resets. The `wpa3-stress` case creates 20 new profiles
and tests hash-to-element with each one.

The `carrier` case observes calls to the ESP32 PHY in the two test
images. It checks that enabling dynamic carrier sense programs a
threshold and disabling it restores normal sensitivity. Each station
must receive five pings in each state on the same DHCP lease.

For [ESP-NOW windows](espnow.md#connected-window-results), `wake` uses
the CedarMAC station and `wake-idf` reverses the roles. Each station
requests an echo from its AP at six consecutive interval events per
policy. The test checks each event gap, echo deadline and ten pings
per policy. The association and DHCP lease must survive both trials.

For `offchannel`, the WPA2 station visits channel 1 for 400 ms while
the AP on channel 6 starts a ping burst. The station enables
maximum modem sleep, cancels a second visit, then makes a 400 ms
ESP-NOW visit on the same WPA2 connection. The test requires
all pings, the same association and DHCP lease and no home-channel
change event. Both boards take each role. Use `offchannel-repeat`
to exercise 16 cancellations at different points in the CedarMAC
station's sleep cycle. Three consecutive M5StickC runs completed
all 48 cycles. The station reasserts buffering directly when it
wakes for a visit and retries a missing power-management ACK after
20 ms and 40 ms before giving up.

For `disconnect`, the CedarMAC station joins the same WPA2 AP 12 times
with a 260 ms discovery dwell covering two beacon periods.
Each cycle checks that the radio entered maximum modem sleep, requests
a disconnect and verifies that the AP removed the station within 3 s.
The station retries a missed disassociation ACK up to three times.
In a separate run, test firmware on the M5StickC suppressed the first
departure frame in each cycle to trigger a timeout. The AP recorded all 12
departures over the air on retry.
With the shorter 90 ms scan minimum, some runs missed the AP during
discovery before they could complete all 12 cycles.

For `power`, keep both boards stationary with enough separation to avoid
receiver saturation. Each AP selects high, medium, low and high ceilings.
The station checks 12 matching beacons and five pings at each step.
The runner requires the low setting to reduce mean RSSI by at least 3 dB
relative to both high readings.

For the `csa` case, CedarMAC runs the AP and ESP-IDF runs the station.
Each channel change test moves from channel 6 to 1 and back and checks
the association ID, channel event and pings in both directions. To test
the CedarMAC station too, install the CedarMAC pair build on **both**
boards and run these cases.

```sh
cedarmac_pair_build -p /dev/ttyUSB1 -b 115200 flash
python tests/wifi_pair.py --case csa-cedar
python tests/wifi_pair.py --case ibss
python tests/wifi_pair.py --case roam
python tests/wifi_pair.py --case roam-repeat
python tests/wifi_pair.py --case rrm
python tests/wifi_pair.py --case btm
python tests/wifi_pair.py --case ft
```

The [IBSS test](ibss.md#two-esp32-boards) uses an open ad-hoc network
with generated test data. Run it only in an isolated lab.

The `rrm-idf` and `btm-idf` cases need `CONFIG_ESP_WIFI_11KV_SUPPORT=y` on the
reference build. If a saved configuration predates this setting,
enable it in menuconfig. Both report cases require two different
tokens, the supplied neighbor details, a timeout event when the AP
stops responding and bidirectional traffic.

Enable `CONFIG_CEDARMAC_RRM_MEASUREMENTS=y` and the pair build's
`CONFIG_CEDARMAC_AP_STATS=y` on CedarMAC for `--case measurements`
(two CedarMAC boards) or `--case measurements-idf` (CedarMAC AP and
stock station). The reference station also needs
`CONFIG_ESP_WIFI_11KV_SUPPORT=y` and `CONFIG_ESP_WIFI_SCAN_CACHE=y`
to advertise all three capabilities. The test requires PMF, distinct
dialog tokens, valid link margin and RCPI, matching channel and BSSID
for both beacon reports and pings in both directions.

Both station implementations returned all three reports on two
M5StickC Plus2 boards on channel 6. The passive interval was 205 TU.
On the ESP-IDF 6.1.1 station the table request returned `EMPTY` when
sent immediately after a passive measurement. The test reads the
initial association cache first. An empty report is valid even if the
peer advertised table support.

For `--case mbo` enable `CONFIG_CEDARMAC_MBO=y` on both pair builds.
For `--case mbo-idf` use the same CedarMAC AP and a reference station
with `CONFIG_ESP_WIFI_MBO_SUPPORT=y`. Both passed on two M5StickC Plus2
boards with PMF required. The AP verified preferences at association,
paused new admissions, received a replacement list and a clear operation,
then resumed admissions. The existing connection passed pings both ways.

The `btm` and `btm-idf` cases use an intentionally absent second
BSSID. Each station queries the AP, receives a suggestion, then handles
an unsolicited suggestion after selecting maximum modem sleep. The AP
must receive status 7 both times. The CedarMAC station also checks its
buffered delivery count and eight-beacon sleep interval.
The [host test](../tests/softap_test.c) runs a second authenticator
in memory to check acceptance and reassociation.

The [roaming test](scan.md#roaming) changes the AP's address while
the station is surveying for a new BSSID. It times the last reply
before the move and the first reply afterwards using the station's
clock. Restore the separate reference build on the second board
before running the stock-driver cases again.

The `roam-repeat` case starts one WPA2 session and moves six times
between channels 6 and 11. It then repeats the six moves with FT-PSK.
Each round trip must return to the original BSSID. Every move requires
a new roaming event, the original IP address, a single DHCP lease
for the session, replies on both sides of the move and five pings
in each direction afterwards.

Use `--case ft-sae` with the paired CedarMAC build on both ESP32s.
It checks a fresh WPA3 join followed by three [FT-SAE](scan.md#ft-sae)
handoffs on channel 6 and verifies the authentication method on both
sides, lease continuity and encrypted traffic.

The `ft` case repeats the same moves using [FT-PSK](#fast-transitions).
Both boards check for an initial FT association before the survey and
a completed FT handoff afterwards. In the cross-channel case the
station also enables maximum modem sleep, requests two neighbor
reports and declines an unavailable target before the move.
The `roam` case requires an ordinary
PSK connection at both stages. The `ft-idf` case uses an ESP-IDF
station with `CONFIG_ESP_WIFI_11R_SUPPORT=y` in the reference build.
The CedarMAC AP checks for an initial handshake, an FT reconnect
to the same AP and an FT reconnect after a BSSID change. Each
reference reconnect starts with an explicit disconnect.
The longer `ft-stress` case checks 25 joins, alternating 12 immediate
reconnects to the same BSSID with 12 changes of BSSID. It checks the
negotiated method and DHCP on every join and ten pings on joins 2,
9, 16 and 25. Each failed attempt stops the test.

On an original M5StickC with DIO flash and no accessories, optionally
enable `CONFIG_CEDARMAC_STICKC_QUIET` and
`CONFIG_CEDARMAC_PEER_STICKC_QUIET` in the respective menuconfig screens
before building. Keep the reference build separate from the standard
[ESP-NOW peer](espnow.md#two-board-test).

The [runner](../tests/wifi_pair.py) creates fresh temporary profiles
for each case and transfers them over USB. It prints test results without
identifiers. Keep any raw serial captures private. The runner resets both
boards on exit. The firmware also stops Wi-Fi after 90 seconds of inactivity.
There is no need to join a test AP from the laptop.

The hidden reference AP uses 100 TU beacons. On each CedarMAC station
connection the runner requires buffered delivery and at least one nap
close to eight beacon periods (819.2 ms). The first power-save report
can precede the downlink packets. In that case the runner waits for
the next report before it disconnects. It also queries `WIFI_STATIS_PS`
and compares the nap count, total PHY-off time, buffered deliveries
and longest nap against that connection's report.

### Testing a busy transmit queue during WPA2 joins

The `roam-busy` case runs the [ordinary roaming test](scan.md#roaming)
with a [test station](../tests/busy_slot.c) that refuses each initial
EAPOL-Key transmission for 12 ms. The radio task keeps running. The
runner checks that the station submitted both deferred replies during
each join and each reassociation. It also checks the lease and traffic
in both directions on the same channel and across channels.

Use the regular CedarMAC pair build on the AP. Keep the linker option
in a separate test build on the station. As above, enable the M5StickC
quiet option in each configuration if needed.

```sh
cedarmac_busy_station_build() {
    idf.py -B build-busy-station -D SDKCONFIG="$PWD/sdkconfig.busy-station" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.pair.defaults" \
        -D CEDARMAC_IDF_APP="$PWD/tests/wifi_pair.c;$PWD/tests/busy_slot.c" \
        -D CMAKE_EXE_LINKER_FLAGS="-Wl,--wrap=tx_dma_start" "$@"
}
cedarmac_busy_station_build -p /dev/ttyUSB0 -b 115200 flash
cedarmac_pair_build -p /dev/ttyUSB1 -b 115200 flash
python tests/wifi_pair.py --case roam-busy
cedarmac_pair_build -p /dev/ttyUSB0 -b 115200 flash
```

### Testing an accepted transition with two boards

The `ft-btm` case uses the ordinary CedarMAC pair build on the station
and a [dedicated test build](../tests/transition_peer.c) on the AP.
The second board advertises its future BSSID on channel 6 while it
can still acknowledge the station's 802.11v response on the original
BSSID. The test checks the chosen target before restarting the AP
at that address. Only one BSSID serves clients at a time.

Use the `cedarmac_pair_build` function above for the first board.
Keep the linker options below specific to the second board's test
directory. They let the fixture schedule beacons between regular AP
transmissions. Enable the quiet option separately in each configuration
when using an original M5StickC.

```sh
cedarmac_transition_peer_build() {
    idf.py -B build-transition-peer -D SDKCONFIG="$PWD/sdkconfig.transition-peer" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;sdkconfig.pair.defaults" \
        -D CEDARMAC_IDF_APP="$PWD/tests/wifi_pair.c;$PWD/tests/transition_peer.c" \
        -D CMAKE_EXE_LINKER_FLAGS="-Wl,--wrap=softap_create,--wrap=softap_destroy,--wrap=softap_next_tx" "$@"
}
cedarmac_pair_build -p /dev/ttyUSB0 -b 115200 flash
cedarmac_transition_peer_build -p /dev/ttyUSB1 -b 115200 flash
python tests/wifi_pair.py --case ft-btm
```

The station obtains neighbor reports, then handles a reply to its
query in the first run and an unsolicited request in the second.
There is no call to `cedarmac_roam()` in either move. Each run requires
an FT handoff on both endpoints, one DHCP lease, probe replies across
the move and five pings in each direction after it.

## ESP-NOW through the Wi-Fi API

The [peer application](../tests/espnow_peer/main/peer.c) can also run
on both boards. It starts an idle station on channel 6 using the public
Wi-Fi API. It never attempts to join an AP. The CedarMAC side includes
the [CSI checks](csi.md#two-board-test). Use separate build directories
from the Wi-Fi test. Verify both ports before replacing either image.
Skip the second flash command if the standard reference peer is already
installed. Run these commands in Bash.

```sh
cedarmac_api_peer_build() {
    local peer="$PWD/tests/espnow_peer/main"
    idf.py -B build-api-peer -D SDKCONFIG="$PWD/sdkconfig.api-peer" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults" \
        -D CEDARMAC_IDF_APP="$peer/peer.c;$peer/endpoint.c;$PWD/tests/csi_check.c" "$@"
}
cedarmac_api_peer_build build
cedarmac_api_peer_build -p /dev/ttyUSB0 -b 115200 flash
idf.py -C tests/espnow_peer -D CEDARMAC_PEER_WIFI_TEST=OFF -p /dev/ttyUSB1 -b 115200 flash
python tests/espnow_pair.py --wake --offchannel --rates --csi
```

The second board uses the [standard ESP-IDF peer](espnow.md#two-board-test)
with `CEDARMAC_PEER_WIFI_TEST` off.
The runner checks both roles before transferring any temporary keys.
With `--wake --csi`, it enables CSI between windows, checks a received
frame and its channel estimate, then verifies that the PHY sleeps again.
Use `--rounds 6` to extend the home-channel test.

## Hardware results

### SmartConfig and live role changes

In the [ESPTouch v2 hardware test](smartconfig.md#laptop-and-two-esp32-boards),
a Linux laptop sent an encrypted Wi-Fi profile over the air. One M5StickC
ran the CedarMAC receiver and the other ran a stock ESP-IDF WPA2 access
point. The receiver joined, obtained a DHCP lease and sent a UDP
acknowledgment that reached the laptop.

Two M5StickC Plus2 boards with ESP-IDF v6.1.1 ran the
[live role test](#changing-roles-while-running) from `9a5e5d2` twice.
The paired CedarMAC build used DFS and AP relay support with the
default isolation policy. The stock peer used the extra TX buffers
from the burst test. The reference client kept one association, one
lease and the same address while the idle station role was removed,
added and removed again. Pings worked both ways after each change.
An attempt to replace the occupied AP with a station was refused.
After the client left, the new station joined the peer AP and
received all five ping replies. The separate `combined` test also
passed. On the first board the API lifecycle test with default API
settings finished each of 12 cycles with eight tasks and 223,780
bytes of free 8-bit heap.

### Key slots, client counters and scans

Two M5StickCs passed `key-split` with an encrypted ESP-NOW peer in
the last reserved slot for each allocation. With six and nine keys,
both boards ran WPA2 station and AP links simultaneously. With ten,
CedarMAC kept its station connected and used the first former AP key
slot for ESP-NOW. After stopping and changing to nine, the AP reused
that slot. All eight encrypted echoes and 50 Wi-Fi pings passed.
The separate `pmf` test passed 40 pings and protected disconnections
initiated by either side with both choices of AP.

In `peer-stats`, the stock station received all five pings before and
after reconnecting. Each association recorded four buffered packets
and six ACKs. The AP indicated traffic in 18 and 20 beacons respectively.
The station woke without issuing a PS-Poll, so the poll and release
counters remained zero. A client that uses PS-Poll is still needed
for that hardware check. Disconnect removed the snapshot. Reusing
the AID produced a new association with fresh sleep counters.

On two M5StickCs with ESP-IDF v6.1.1, `quality` passed twice with
CedarMAC as the station and twice as the AP. Both roles reported TX
and RX rates and background noise after bidirectional pings. Disconnect
invalidated the old readings and reconnect changed the `association`
value used to distinguish sets of counters.

With a stock ESP-IDF AP, `multi-scan` found a hidden network listed
last among four names. In `scan-connect` the station joined the chosen
hidden BSSID with zero additional discovery dwells. Each case passed
three times, including WPA2, DHCP and ping.

### ESP-IDF station example

An M5StickC ran ESP-IDF v6.1.1's `examples/wifi/getting_started/station`
with the [SDK patch](integration.md#install-in-a-dedicated-sdk-checkout).
The example source was unchanged. Only the flash size (4 MB) and temporary
credentials changed. A second M5StickC ran a stock ESP-IDF WPA2 AP on
channel 6. The station obtained a DHCP lease, reconnected automatically
after an AP restart and answered all five pings on each connection.
Use disposable credentials because the example prints them over serial.

### WPA3 and WPA2 joins

Two M5StickCs exchanged station and AP roles. The full `wpa3` run
returned 180 of 180 pings across 12 SAE joins and six WPA2 joins.
Both SAE methods, transition mode and explicit WPA2 PMF opt-out worked
in each direction. An earlier run lost one downlink ping. A separate
mixed AP returned 20 of 20 gateway replies over two connections with
the station set to require WPA3.

The `wpa3-cache` run returned 30 of 30 pings across an initial SAE
exchange, a cached reconnect and a full SAE retry after resetting the
reference AP. The paired test checks which authentication requests the
station sends on each join. In a stress run, one scan missed a newly
started AP. A repeat completed all 20 fresh hash-to-element joins
with DHCP.

During rapid profile changes, the stock AP twice failed to report a
departure within three seconds. A separate run checked 45 disassociations
against the station's transmit results. The AP recorded all 45, including
seven for which the station received no ACK. One join needed a second
scan. These tests kept the original retry limit and timeouts.

With WPA2 and PMF required, the CedarMAC and ESP-IDF v6.1.1 M5StickCs
each acted as station and AP. Four joins obtained DHCP leases and
returned 40 of 40 pings. Each role accepted the peer's protected
departure. An independent configuration test matched the stock
driver's PMF opt-out and FTM return values.

### Country and transmit power

The country test passed with each M5StickC acting as the AP in turn.
CedarMAC and ESP-IDF v6.1.1 both reported the peer's Country element,
adopted the code on association, completed DHCP and ping, and restored
`01` on disconnect. The 12-cycle lifecycle test also checked a one-channel
manual plan and restored the automatic plan while the radio was running.

The power test on channel 6 received 20 of 20 pings with each AP.
Each RSSI value is the peer's mean over 12 beacons. The boards exchanged
roles, so the results include their different antennas and calibrations.

| AP | Requests (¼ dBm) | PHY readback (¼ dBm) | Peer RSSI (dBm) |
| --- | --- | --- | --- |
| CedarMAC | 80, 44, 8, 80 | 75, 41, 5, 75 | −50, −56, −68, −53 |
| ESP-IDF v6.1.1 | 80, 44, 8, 80 | 69, 43, −1, 69 | −50, −54, −55, −51 |

These observations show the direction of the change. Use a calibrated
RF setup to measure absolute output. The API accepts signed readbacks,
including values below the smallest allowed request.

### Wi-Fi roles and roaming

Two M5StickC boards with ESP32-PICO-D4 chips and ESP-IDF v6.1.1 ran
the paired test with the checks from `12e2269`. The main suite received
**75 of 75** ping replies. All pings carried 960 data bytes.

| Case | Checks |
| --- | --- |
| ESP-IDF station on CedarMAC AP | Initial join and reconnect, probe events, HT20, client AID, DHCP and pings in both directions, including downlink after selecting maximum modem sleep. |
| CedarMAC station on hidden ESP-IDF AP | Directed discovery, two joins, leases, buffered downlink and maximum modem sleep with an eight-beacon listen interval. |
| Both boards in APSTA | Two independent WPA2 links on separate subnets, traffic in both directions, one station reconnect while the other link kept working, then a local client disconnect by AID and the expected leave reason. |
| Additional `hidden-ap` case | The ESP-IDF station joined the hidden CedarMAC AP twice and received 20 of 20 ping replies across the two connections. |

The separate `vendor` case passed with both choices of AP. Each initial
connection exposed two markers in each of the five management frame
types. After removing slot 1, a new scan and WPA2 association showed
only slot 0 in each type. All four connections obtained a DHCP lease
and returned five ping replies each.

Both the CedarMAC station and the ESP-IDF station received two 802.11k
neighbor reports from the CedarMAC AP. Both received a timeout event
after the AP stopped answering. Each link then passed five pings in
each direction.

Both stations also sent an 802.11v query with reason 5 and one
candidate. Both declined the missing target in the reply and in an
unsolicited request after enabling maximum modem sleep. The CedarMAC
station reported an eight-beacon nap and buffered delivery. The original
WPA2 association stayed up and all ten pings passed in each case.

The [two-board acceptance test](#testing-an-accepted-transition-with-two-boards)
passed with a CedarMAC station and AP. In one run the move following
the station's query needed a second FT authentication attempt. It
returned 33 of 40 probes at 50 ms intervals with a 714.8 ms gap.
The unsolicited move returned 39 of 40 with a 230.3 ms gap. Both
measurements include the AP restart. In a repeat both moves returned
33 of 40, with gaps of 743.0 and 755.4 ms. All four moves kept the
lease and passed all ten post-move pings.

The two M5StickCs completed `roam-repeat` with one lease for all six
ordinary moves and one for all six FT moves. The station returned to
its original BSSID three times in each session. It received 450 of
480 probes during the moves, including time spent restarting the AP.
After the moves, **120 of 120** pings succeeded across both directions.

During development of `roam-repeat` one initial FT scan missed the AP
after a profile change (reason 201). In a separate check all 16 joins
alternating ordinary WPA2 and FT-PSK profiles found the AP on the first
scan. Another run stopped on one missing uplink ping after a successful
return to the original BSSID. The causes of those two misses remain
unconfirmed. The runner still requires all ten pings after each move.

The `ft-idf` case passed all 30 pings with the ESP-IDF station.
The CedarMAC AP reported the initial FT-PSK association and both
fast reconnects. The station disconnected and rejoined the same AP
immediately, then rejoined after a BSSID change. The separate
[CedarMAC handoff test](scan.md#80211r-fast-bss-transitions)
checked that a move without an explicit disconnect kept the lease.

In one repeat on `99cdb7a` the ESP-IDF station reported association
failure (reason 203) after the BSSID change. Four repeats and the
25-join stress test then passed on that build. With the retry handling
in `a6698ff` the three-join test and two 25-join runs passed, including
all 40 pings per long run. The cause of the single failure remains
unconfirmed.

### Statistics, rates and hidden networks

The `stats` case checked the five individual masks, all groups,
zero and an unknown bit before start, in each role and after stop.
Both drivers returned success, including for fast-connect cleanup.
The reference emitted no counter lines with the test log settings.
CedarMAC reported active traffic in both roles and zero counters after
stop. The boards exchanged 20 successful pings across both links.

The `ofdm` case checked both choices of AP and all four combinations
of the two boards' 11b settings. Each receiver counted marked frames from the
other board. Both drivers continued to advertise 11b and OFDM rates.
With 11b disabled, all five tagged frame types used 6 Mbps. After enabling
11b, both drivers used 1 Mbps for beacons, probes and association requests.
The ESP-IDF AP sent its association response at 6 Mbps and the CedarMAC
AP used 1 Mbps. All eight joins completed WPA2 and DHCP and returned
**80 of 80** pings. Host tests also force repeated data retries to check
the rate floor with legacy and HT20 clients.

With the driver from `ed1da91`, a run of all five commands above
received **215 of 215** replies across the main suite and the
`hidden-ap`, `vendor`, `stats` and `ofdm` cases.

The `hidden-ap` case had intermittent discovery misses. An explicit scan
occasionally returned no record. A connection attempt also reported
`WIFI_REASON_NO_AP_FOUND` after a successful scan. A 600 ms delay did
not eliminate the issue. A subsequent series of 20 joins succeeded
without that delay. The runner reports a miss immediately.

With the firmware from `4e75563`, the hidden AP test recorded longest
naps of 776 ms and 810 ms on the two connections. After reconnecting
the station reported no buffered deliveries at 5.2 seconds and three
at 15.3 seconds on the same association. Waiting for that second
snapshot avoids ending the test before it can verify buffering.

### Shutdown and restart

On the CedarMAC board the shutdown test at `8e2c3ab` completed 12 cycles.
Each cycle cancelled a blocking scan from a separate task, stopped Wi-Fi
from a scan-completion event, released ADC2 and deinitialized the driver.
Each final snapshot showed eight tasks and 213,868 bytes free.
The test uses an internal IDF lock API to check ADC2 ownership without
taking any measurements. A later [regression test](../tests/idf_lifecycle.c)
resets the driver from another task while it processes a synthetic
password with Wi-Fi stopped. Before `fd1c93a` the previous profile could
reappear after reset. The corrected driver left the profile empty and
passed all 12 shutdown cycles again. The test also checks the 11b rate
setting before initialization, with an invalid interface, during operation
and between restarts. With `ed1da91` all 12 cycles ended with eight tasks
and 213,804 bytes free.

With [automatic light sleep](sleep.md#automatic-light-sleep) enabled,
the lifecycle test alternated between an application that already
allowed CPU sleep and one that left it disabled. The radio preserved
both CPU frequency limits and restored the original policy at the end
of each cycle. All 12 snapshots showed eight tasks and 212,332 bytes free.

A separate station test called `esp_wifi_connect()` from the start event,
obtained three leases across reconnects and switched to maximum sleep.
With the enlarged ARP queue two runs received 369 and 370 replies out
of 370 each, including ten spaced downlink packets. Another run without
ARP diagnostics at `4e75563` received 370 replies. It finished six
stop and deinit cycles with 213,568 bytes free each time. The example
also built as C++ and with HT and modem sleep disabled.

### ESP-NOW and CSI on hardware

An ESP-NOW test through the API missed an acknowledgment for one
1,000-byte clear message. The next two runs completed six and three
rounds respectively. All 1,018 messages in those runs passed the byte
checks, including 160 encrypted messages used to verify CSI.
With the shared peer application above, one run missed an acknowledgment
for a 249-byte encrypted payload at HT20 MCS0. Two repeats each passed
all 626 delivery checks, including 80 with the CSI checks enabled.
