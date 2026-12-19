# CedarMAC for ESP32

An open-source Wi-Fi MAC in C for the **original ESP32**, including ESP32-PICO-D4.
The MAC and WPA handshake build from source. The PHY and RTC still use Espressif binaries.

## Build your project

Run from your project root with ESP-IDF v6.1.1 active.

```sh
git clone https://github.com/nuclearcat/cedarmac.git ../cedarmac
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" \
    -D EXTRA_COMPONENT_DIRS=../cedarmac/components build
```

Look for `CedarMAC link check passed`. [More build options](docs/integration.md)

## Patch ESP-IDF (optional)

After cloning, install once for **all original ESP32 projects** using the active SDK.
The [installer](docs/integration.md#install-in-a-dedicated-sdk-checkout) renames the stock Wi-Fi archives.

```sh
python3 ../cedarmac/tools/patch_idf.py install
idf.py build
```

Restore stock Wi-Fi with
`python3 ../cedarmac/tools/patch_idf.py remove`.

## Standalone run

Use a 4 MB ESP32, a USB data cable and a 2.4 GHz WPA2-Personal network.
Start in the directory containing your [ESP-IDF v6.1.1 installation](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/get-started/).
Enter the SSID and passphrase at the hidden prompts. For channels 12 or 13,
add `--channel 12` or `--channel 13` to the configure command where permitted.

```sh
git clone https://github.com/nuclearcat/cedarmac.git
cd cedarmac
. ../esp-idf/export.sh
umask 077
python3 tools/configure.py
idf.py build
python -m serial.tools.list_ports
```

Replace `/dev/ttyUSB0` with your port. Flashing replaces the firmware.

```sh
idf.py -p /dev/ttyUSB0 -b 115200 flash monitor
```

Look for `DHCP address` and `Gateway ping received`. Exit with **Ctrl+]**.
**Keep `wifi.local.h` and builds private.** The derived key is readable from unencrypted flash.

[Test WPA3 over USB](docs/api.md#test-a-wpa3-station-over-usb) · [Scan without credentials](docs/api.md#try-a-passive-scan) · [Troubleshooting](docs/guide.md#check-the-station-connection) · [Build and test guide](docs/guide.md)

## Feature comparison

Original ESP32 with [ESP-IDF v6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html).
✅ Supported · 🟡 Partial · ❌ Missing

| Feature | CedarMAC | [Espressif](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html) | CedarMAC scope |
| --- | :---: | :---: | --- |
| Station, [SoftAP and APSTA](docs/softap.md) | ✅ | ✅ | Up to four AP clients, one shared channel |
| [802.11b/g/n](docs/ht.md) | ✅ | ✅ | Station HT20/HT40, AP HT20 |
| A-MPDU / A-MSDU | 🟡 | ✅ | Eight-frame RX window, paired A-MPDU TX, A-MSDU RX only |
| [Active, passive and hidden scans](docs/scan.md) | ✅ | ✅ | Directed probes are optional |
| [Roaming](docs/scan.md#roaming) | 🟡 | ✅ | 802.11k neighbor reports, 11v BTM, 11r FT-PSK |
| Open, WPA and WPA2-Personal | ✅ | ✅ | Legacy WPA on station only |
| [Protected management frames](docs/api.md#protected-management-frames) | ✅ | ✅ | Optional or required, CCMP and BIP-CMAC-128 |
| [WPA3-Personal](docs/api.md#wpa3-personal) | ✅ | ✅ | Station and SoftAP APIs, SAE group 19, PMF, WPA2/WPA3 transition mode |
| [Enterprise and OWE](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-security.html) | ❌ | ✅ | |
| [Modem sleep and DFS](docs/sleep.md) | ✅ | ✅ | Minimum, maximum and configurable listen interval |
| [Automatic light sleep while connected](docs/sleep.md#automatic-light-sleep) | ✅ | ✅ | Opt-in with minimum or maximum modem sleep after DHCP |
| [Monitor](docs/monitor.md) and [CSI](docs/csi.md) | ✅ | ✅ | Receive filters and channel estimates |
| [ESP-NOW](docs/espnow.md) | ✅ | ✅ | v1/v2, broadcast, CCMP and [channel switching](docs/espnow.md#temporary-channels) |
| [Scheduled ESP-NOW wake windows](docs/espnow.md#scheduled-receive-windows) | ✅ | ✅ | Standalone or station, millisecond interval and receive window |
| [Country settings](docs/api.md#country-settings) | ✅ | ✅ | Channels 1–13, automatic or manual, RAM only |
| [Transmit power control](docs/api.md#transmit-power) | ✅ | ✅ | Calibrated PHY limit and readback |
| [Dynamic carrier sense](docs/api.md#dynamic-carrier-sense) | ✅ | ✅ | Station sensitivity follows the AP beacon signal |
| [FTM ranging](docs/api.md#fine-timing-measurement) | ❌ | ❌ | Original ESP32, compatible return values only |
| [Raw 802.11 transmission](docs/api.md#raw-80211-transmission) | ✅ | ✅ | Discovery, action and non-QoS data frames |
| [Remain on channel and action TX](docs/api.md#off-channel-requests) | 🟡 | ✅ | Station visits up to 500 ms while connected, AP stays home |
| [Wi-Fi API](docs/api.md#api-inventory) | 🟡 | ✅ | 89 of 89 `esp_wifi.h` functions, RAM profiles, partial option support |

[Roadmap](TODO.md) · [Benchmarks](docs/guide.md#benchmark-laptop-to-esp32-throughput) · [Memory comparison](docs/sleep.md#automatic-sleep-results-on-the-m5stickc) · [Driver internals](docs/guide.md#what-runs-on-the-board) · [Attribution and licenses](NOTICE.md)
