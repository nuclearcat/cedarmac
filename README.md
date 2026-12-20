# CedarMAC for ESP32

**Open-source Wi-Fi and ESP-NOW for the original ESP32.** CedarMAC replaces
Espressif’s precompiled Wi-Fi MAC and ESP-NOW libraries. Your app still calls
[`esp_wifi_connect()`](https://github.com/nuclearcat/cedarmac/blob/e6b6e5dc686397d4648a7ec68f2b2351cf59fb20/components/cedarmac/idf_wifi.c#L294).
Now you can follow it [into the driver](https://github.com/nuclearcat/cedarmac/blob/e6b6e5dc686397d4648a7ec68f2b2351cf59fb20/components/cedarmac/idf_driver.c#L897-L907).

[Build](#build-your-project) · [Features](#feature-comparison) · [Benchmarks](#benchmarks) · [Why CedarMAC?](#why-cedarmac) · [Sponsor a feature](#support-development)

Run an 802.11b/g/n station, access point or both. CedarMAC builds
[WPA2 and WPA3-Personal authentication](NOTICE.md#hostap-and-test-data) from source.
[Espressif’s station example](docs/api.md#hardware-results) runs unchanged.
Our [SoftAP switched channels twice](docs/scan.md#channel-switches) without
disconnecting a stock ESP-IDF client.

**[ESP-IDF v6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/get-started/) · 2.4 GHz.**
The Wi-Fi API keeps profiles in RAM by default. [NVS storage is optional](docs/api.md#flash-storage).
The PHY and RTC still require Espressif binaries.

**[Security status](SECURITY.md) · Verification incomplete.**
See the [CVE register](docs/cve-status.md) for evidence and open checks.

## Build your project

With ESP-IDF active, run this from your project root. Your original
`sdkconfig` stays intact.

```sh
git clone https://github.com/nuclearcat/cedarmac.git ../cedarmac
if [ -f sdkconfig ] && [ ! -e sdkconfig.cedar ]; then
    cp sdkconfig sdkconfig.cedar
fi
idf.py -B build-cedar -D SDKCONFIG="$PWD/sdkconfig.cedar" \
    -D EXTRA_COMPONENT_DIRS=../cedarmac/components build
```

Look for `CedarMAC link check passed`. Use `-B build-cedar` for subsequent
`idf.py` commands. Keep private settings and build outputs out of Git.

[Application requirements](docs/integration.md#application-requirements) · [Prebuilt library](docs/integration.md#use-a-prebuilt-library) · [Standalone run](#standalone-run)

## Patch ESP-IDF (optional)

<details>
<summary>Use CedarMAC for all original ESP32 projects in one SDK checkout</summary>

After cloning, run the [installer](docs/integration.md#install-in-a-dedicated-sdk-checkout)
with a dedicated ESP-IDF v6.1.1 checkout active. It renames the stock ESP32
Wi-Fi archive directory. Keep the CedarMAC checkout in place.

```sh
python3 ../cedarmac/tools/patch_idf.py install
idf.py -B build-cedar-sdk build
```

Before updating the SDK or moving CedarMAC, restore stock Wi-Fi with
`python3 ../cedarmac/tools/patch_idf.py remove`. Use a fresh build directory
when switching drivers.

</details>

## Standalone run

To try CedarMAC without an existing project, use a 4 MB original ESP32, a USB
data cable and a 2.4 GHz WPA2-Personal network. Start in the directory
containing `esp-idf`. Skip the clone if you already have `cedarmac` there.

The setup tool prompts privately for your SSID and passphrase. The board
scans channels 1–11 by default. For channels 12 or 13, add `--channel 12`
or `--channel 13` to the configure command where permitted.

```sh
git clone https://github.com/nuclearcat/cedarmac.git
cd cedarmac
. ../esp-idf/export.sh
umask 077
python3 tools/configure.py
idf.py build
python -m serial.tools.list_ports
```

**Keep `wifi.local.h` and builds private.** The derived key is readable from
unencrypted flash. Replace `/dev/ttyUSB0` with your port. Flashing replaces
the firmware on that board.

```sh
idf.py -p /dev/ttyUSB0 -b 115200 flash monitor
```

Look for `DHCP address` and `Gateway ping received`. Exit with **Ctrl+]**.

[Scan without credentials](docs/api.md#try-a-passive-scan) · [Test WPA3 over USB](docs/api.md#test-a-wpa3-station-over-usb) · [Troubleshooting](docs/guide.md#check-the-station-connection) · [Build and test guide](docs/guide.md)

## Feature comparison

IDF refers to [Espressif’s stock driver](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/overview.html)
on the original ESP32 with ESP-IDF v6.1.1. Notes under each feature describe CedarMAC.

✅ Supported · 🟡 Partial · ❌ Missing

| Feature and CedarMAC limits | CedarMAC | [IDF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_wifi.html) |
| --- | :---: | :---: |
| [Station, SoftAP and APSTA](docs/softap.md)<br>*One shared channel, [four AP clients by default](docs/api.md#sharing-pairwise-keys), [optional IPv4 routing and NAT](docs/softap.md#ipv4-routing-and-nat)* | ✅ | ✅ |
| [802.11b/g/n](docs/ht.md)<br>*Station and [SoftAP](docs/softap.md#ht40) HT20/HT40* | ✅ | ✅ |
| [A-MPDU / A-MSDU](docs/ht.md#receive-path)<br>*Eight MPDUs per TX window and up to 32 per RX window, [optional paired A-MSDU TX](docs/ht.md#transmit-a-msdus) on the station* | 🟡 | ✅ |
| [Active, passive and hidden scans](docs/scan.md)<br>*Optional directed probes* | ✅ | ✅ |
| [Roaming](docs/scan.md#roaming)<br>*802.11k neighbors and [measurements](docs/scan.md#80211k-measurements), 11v BTM, 11r FT-PSK and FT-SAE, [2.4 GHz MBO](docs/api.md#multi-band-operation)* | 🟡 | ✅ |
| Open, WPA and WPA2-Personal<br>*Legacy WPA on station only* | ✅ | ✅ |
| [WPA3-Personal](docs/api.md#wpa3-personal)<br>*Station and SoftAP, SAE group 19, WPA2/WPA3 transition mode* | ✅ | ✅ |
| [Protected management frames](docs/api.md#protected-management-frames)<br>*Optional or required, CCMP and BIP-CMAC-128* | ✅ | ✅ |
| [Enhanced Open](docs/api.md#enhanced-open)<br>*OWE-only station and SoftAP, group 19* | ✅ | ✅ |
| [Enterprise](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-security.html) | ❌ | ✅ |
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
| [Wi-Fi and Bluetooth coexistence](docs/integration.md#bluetooth-le)<br>*One NimBLE link during station traffic and Wi-Fi restart* | 🟡 | ✅ |
| [FTM ranging](docs/api.md#fine-timing-measurement)<br>*Original ESP32, compatibility calls only* | ❌ | ❌ |
| [Wi-Fi API](docs/api.md#api-inventory)<br>*89 of 89 `esp_wifi.h` functions, [some options differ](docs/api.md#remaining-gaps)* | 🟡 | ✅ |
| [Flash-backed profiles](docs/api.md#flash-storage)<br>*Opt in with `CONFIG_CEDARMAC_NVS=y`. Tested in QEMU* | ✅ | ✅ |

Two M5StickCs verified [live link quality](docs/api.md#live-link-quality),
[multi-SSID scans](docs/api.md#multi-ssid-scans) and
[joining from scan results](docs/api.md#connect-from-a-scan-result).
The [community checklist](TODO.md#implementing-community-wishes) tracks testing for
[ESP-NOW deadlines](docs/espnow.md#retry-limits-and-packet-deadlines),
[four-address bridging](docs/wds.md) and [ad-hoc Wi-Fi](docs/ibss.md).

[Hardware tests](docs/api.md#hardware-results) · [Driver internals](docs/guide.md#what-runs-on-the-board) · [Roadmap](TODO.md)

## Benchmarks

With `-Os`, [ESP-IDF’s station example](docs/integration.md#compare-build-sizes)
uses **443,472 bytes of flash** with station-only CedarMAC and **666,464**
with stock ESP-IDF. The [four-buffer build](docs/integration.md#receive-buffers)
saves 28,144 bytes of IRAM and uses 9,356 more bytes of static DRAM than stock.
After DHCP, it left [31,596 more bytes of free heap](docs/integration.md#station-heap-and-throughput)
than full CedarMAC on an M5StickC.

Test your own access point with the [iPerf 2 receiver](docs/guide.md#benchmark-laptop-to-esp32-throughput).
It measures TCP throughput, UDP loss and jitter on the ESP32. The laptop
runner checks both ends of each transfer and reports the median over
repeated runs.

[Firmware size and RAM](docs/integration.md#compare-build-sizes) · [Tune IRAM use](docs/integration.md#instruction-ram) · [Light sleep measurements](docs/sleep.md#automatic-sleep-results-on-the-m5stickc) · [802.11n test history](docs/ht.md#matched-ht20-check)

## Why CedarMAC?

**When you choose a Wi-Fi chip for your next product, who will be able to fix its driver five years from now?**

Your device may stay in service for a decade. Espressif provides
[30 months of security fixes per ESP-IDF release line](https://docs.espressif.com/projects/esp-product-security/en/latest/security-response.html).
What if the only fix for a Wi-Fi bug requires a new SDK, and that update
breaks reconnection after sleep?

For covered devices placed on the EU market from 11 December 2027, the
[EU Cyber Resilience Act](https://eur-lex.europa.eu/eli/reg/2024/2847/oj/eng#art_13)
generally requires manufacturers to handle vulnerabilities for at least
five years. That includes vulnerabilities in third-party components.

With access to the driver source, your team can review a change, backport a
fix and test it on the hardware you shipped. You can also add a missing
feature, trim the firmware to fit your product and share the improvement
with the next team.

**A message to silicon vendors.** When you ship a binary blob, engineers who
could have submitted patches end up filing support tickets. Some potential
customers will simply choose another chip. You may never hear from them.

**And to our friends at Espressif,** you make excellent hardware. Let’s make
the software equally open. CedarMAC is here, and I’d be happy to work with
you to bring an open-source Wi-Fi driver to ESP-IDF.

## Support development

If CedarMAC saves your company engineering time or makes a product possible,
consider reinvesting a small part of those savings into its development.

**Sponsor a feature your product needs** or help fund compatibility testing.
Spare ESP32 boards would help me [test all four SoftAP clients at once](TODO.md#-hardware-validation)
while clients sleep and group keys change. Access points and test equipment
are welcome too, especially a router that gives your product trouble.

I’m also available for **custom development, hardware integration,
troubleshooting and commercial support**.

📧 [cedar32@nuclearcat.com](mailto:cedar32@nuclearcat.com) · 💬 [Telegram @nuclearcatlb](https://t.me/nuclearcatlb)

## License and acknowledgments

CedarMAC’s own code is available under the [MIT License](LICENSE).
See [NOTICE.md](NOTICE.md) for acknowledgments and third-party licenses,
including the [ESP-IDF license](ESP-IDF-LICENSE.txt).
