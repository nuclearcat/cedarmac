# CedarMAC security status

**14 Wi-Fi software checks passed · 5 device checks pending · 21 December 2026**

We checked [CedarMAC `52a12f3`](https://github.com/nuclearcat/cedarmac/tree/52a12f3067a06af52d8208b01a2b4053d2a3867a)
for ESP32 with ESP-IDF v6.1.1 and selected Hostap 2.12.2 sources. The
[host tests](tests/run.sh) passed with default flags and with `-O2`.
Four [firmware builds](docs/cve-status.md#build-evidence) passed the link
and feature checks. No physical device was used.

The register tracks the 103 distinct IDs in the [20 December source list](docs/cve-status.md#sources).
Each row describes the evidence available for that ID. Passing a control
check does not certify a product or rule out every condition in an advisory.

| [CVE register](docs/cve-status.md) | IDs | What the evidence shows |
| --- | ---: | --- |
| [Software controls checked](docs/cve-status.md#software-controls-checked) | 14 | Source review and host tests cover the listed Wi-Fi behavior. |
| [Device check](docs/cve-status.md#device-check) | 5 | Check the silicon revision and provisioning records. |
| [Fix verified in source history](docs/cve-status.md#fix-verified-in-source-history) | 2 | The tested SDK and lwIP histories contain the DNS and DHCP fixes. |
| [Version checked](docs/cve-status.md#version-checked) | 10 | The selected upstream release meets the vendor’s version guidance. |
| [Feature absent](docs/cve-status.md#feature-absent) | 65 | The four builds omit or disable the affected feature. |
| [Outside this target](docs/cve-status.md#outside-this-target) | 7 | The advisory covers a different chip, port or implementation. |

## Before shipping

Check your silicon revision, bootloader, eFuse settings and provisioning
records against the [five device advisories](docs/cve-status.md#device-check).
Compare your image with the [reviewed configurations](docs/cve-status.md#build-evidence).
The host tests simulate DMA and key registers. See the
[verification limits](docs/cve-status.md#more-evidence-needed). The review
excludes the internals of Espressif’s `libphy.a` and `librtc.a`, your
application and its additional dependencies.

Optional [Wi-Fi profile storage](docs/api.md#flash-storage) stores
configured credentials in the default NVS partition.
Use [NVS encryption](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/storage/nvs_encryption.html)
to protect them at rest.

If you enable [SmartConfig](docs/smartconfig.md), use a short, user-initiated
setup window. AirKiss, ESPTouch v1 and plain v2 expose
the Wi-Fi settings to nearby receivers. For encrypted v2 use a device-specific
setup key and a phone app that generates a fresh IV. CedarMAC rejects the
legacy fixed-IV mode covered by [CVE-2024-53845](https://github.com/espressif/esp-idf/security/advisories/GHSA-wm57-466g-mhrr).

The [Bluetooth test builds](docs/integration.md#bluetooth-le) enable the
ESP-IDF controller and host stack. Review Bluetooth advisories separately
for those builds.

## Private reports

Email [cedar32@nuclearcat.com](mailto:cedar32@nuclearcat.com) with the
CedarMAC revision, ESP-IDF version, target and a description of the problem.
Leave out network names, credentials and private keys.
