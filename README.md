# CedarMAC

**CedarMAC runs directly on the ESP32 and controls its built-in 2.4 GHz radio.**
It replaces Espressif’s Wi-Fi MAC and ESP-NOW binaries with open-source C.
We test over the air on M5StickC and M5StickC Plus2 boards. More chips planned.

[Build](#build-your-project) · [Features](FEATURES.md) · [Hardware tests](TESTING.md) · [Benchmarks](BENCHMARKS.md) · [Roadmap](ROADMAP.md) · [Why CedarMAC?](#why-cedarmac) · [Sponsor a feature](#support-development)

## Build your project

With ESP-IDF active, run this from your project root (`IDF_TARGET=esp32`).
Your `sdkconfig` stays intact.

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
When [porting a stock project](docs/integration.md#porting-an-existing-project),
check the [ESP-IDF compatibility results](docs/idf-compatibility.md).
Roaming, SmartConfig and saved Wi-Fi profiles may need changes.

[Application requirements](docs/integration.md#application-requirements) · [Prebuilt library](docs/integration.md#use-a-prebuilt-library) · [Standalone run](#standalone-run)

### Integration and diagnostics

- [Extend Wi-Fi to a sensor](examples/ipv4_relay/) with one ESP32. Your router gives the sensor its own LAN address. Reach it directly without WDS, NAT or port forwarding.
- Run [two SoftAP SSIDs](docs/softap.md#two-virtual-softap-networks) on one ESP32 with independent WPA2 or WPA3 settings, DHCP servers and IPv4 subnets. They share one 20 MHz channel and use both receivers, leaving no Wi-Fi uplink. The default build uses [no extra idle heap](docs/softap.md#idle-memory).
- Keep your own [ESP-NETIF interfaces](docs/api.md#custom-wi-fi-interfaces) for station and SoftAP.
- Enable [independent ESP-NOW retries](docs/espnow.md#independent-retries) so a silent peer does not hold up a ready peer during retry waits.
- Use the [station recorder](docs/api.md#station-incident-recorder) to keep recent queue, memory and radio events in RAM through a disconnect.
- Compare packet loss and latency on an [existing WPA2 access point](docs/sleep.md#existing-wpa2-ap-burst-test) with one USB-connected ESP32 and a wired Linux sender. Add `--timings run.csv` to record each request. The [OpenWrt results](docs/openwrt.md) cover CedarMAC, stock ESP-IDF and [recovery after a failed wake](docs/openwrt.md#recovery-after-a-failed-wake).
- For [Classic Bluetooth](docs/integration.md#optional-classic-scheduler), the experimental scheduler uses ESP-IDF's proprietary `libcoexist.a`. It is off by default. One laptop L2CAP link passed both startup orders with a separate Wi-Fi AP. [Sustained traffic](docs/sleep.md#matched-channel-tests) can lose replies, and [Classic on both ESP32 boards](docs/integration.md#classic-on-both-esp32-boards) remains unreliable.

- Try the experimental [ESP32-S2 port](docs/esp32s2.md): station, SoftAP, ESP-NOW, monitor, CSI and the ESP-IDF API, with [nanosecond frame times](docs/ranging.md).
- The [ESP32-S3 and ESP32-C3 port](docs/esp32s3-c3.md) covers the same roles and is also experimental.

### ESP-NOW on Linux and OpenWrt

Use the [standalone sender and receiver](tools/espnow/README.md) on a Linux
computer or OpenWrt router with a compatible 2.4 GHz Wi-Fi adapter. The
Linux program needs no ESP-IDF or USB connection. You can also
[ping an ESP32 from OpenWrt](docs/espnow-openwrt.md) while the AP stays up.

### Tested on ESP32 boards

In the [SmartConfig test](docs/smartconfig.md#laptop-and-two-esp32-boards),
a laptop sent encrypted Wi-Fi settings to one M5StickC. The board joined
the other M5StickC’s WPA2 network and sent a UDP acknowledgment back to
the laptop. See [hardware results and test procedures](TESTING.md).

## Patch ESP-IDF (optional)

<details>
<summary>Use CedarMAC for all projects targeting <code>esp32</code> in one SDK checkout</summary>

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

To try CedarMAC without an existing project, use an ESP32 board with 4 MB
of flash, a USB data cable and a 2.4 GHz WPA2-Personal network. Start in the directory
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

[Scan without credentials](docs/api.md#try-a-passive-scan) · [Send Wi-Fi settings from Linux](docs/smartconfig.md#send-from-linux) · [Test WPA3 over USB](docs/api.md#test-a-wpa3-station-over-usb) · [Troubleshooting](docs/guide.md#check-the-station-connection) · [Build and test guide](docs/guide.md)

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
