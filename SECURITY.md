# CedarMAC security status

**Verification incomplete · 20 December 2026**

The review accounts for all 103 distinct CVE IDs in the
[listed sources](docs/cve-status.md#sources). Fourteen still need evidence
about CedarMAC’s behavior. Five depend on the chip and its configuration.
These counts describe open checks. They do not establish that a device is
vulnerable or safe to deploy.

This assessment covers [CedarMAC `79ef3e0`](https://github.com/nuclearcat/cedarmac/tree/79ef3e00f6788cf619771b1123dc5d7c552f05d6)
on the original ESP32 with ESP-IDF v6.1.1 and selected Hostap 2.12.2 sources.

| [CVE register](docs/cve-status.md) | IDs | What the evidence shows |
| --- | ---: | --- |
| [More evidence needed](docs/cve-status.md#more-evidence-needed) | 14 | Related tests cover only part of the required behavior. |
| [Device check](docs/cve-status.md#device-check) | 5 | Check the silicon revision and provisioning records. |
| [Fix verified in source history](docs/cve-status.md#fix-verified-in-source-history) | 2 | The tested SDK and lwIP histories contain the DNS and DHCP fixes. |
| [Version checked](docs/cve-status.md#version-checked) | 10 | The selected upstream release meets the vendor’s version guidance. |
| [Feature absent](docs/cve-status.md#feature-absent) | 65 | The three builds omit or disable the affected feature. |
| [Outside this target](docs/cve-status.md#outside-this-target) | 7 | The advisory covers a different chip, port or implementation. |

## What remains open

An update to Espressif’s Wi-Fi library does not update CedarMAC’s independent
implementation. The remaining Wi-Fi checks cover four areas.

| Area | IDs | Evidence still needed |
| --- | ---: | --- |
| Protected connections | 1 | Protection stays in force for the life of the association. |
| Wi-Fi fragments and aggregation | 6 | Station and SoftAP enforce the same receive policy and discard unsupported fragments. |
| Key management | 6 | Pairwise, group and roaming key operations preserve the required security state. |
| ESP-NOW | 1 | The full receive path enforces the length limits checked on the host. |

The [host suite](tests/run.sh) passed. Three clean firmware builds passed the
link check. No board was accessed. All three builds retain Espressif’s
`libphy.a` and `librtc.a`. The review excludes the internals of these binaries
and does not cover your application or its full dependency tree.

Before shipping, compare your build and installed bootloader with the
[reviewed configurations](docs/cve-status.md#build-evidence). Reassess any
features or packages you enable separately.

Optional [Wi-Fi profile storage](docs/api.md#flash-storage) was added after
this review. It stores configured credentials in the default NVS partition.
Use [NVS encryption](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/storage/nvs_encryption.html)
to protect them at rest.

Optional [SmartConfig](docs/smartconfig.md) also postdates this review.
Use a short, user-initiated setup window. AirKiss, ESPTouch v1 and plain v2 expose
the Wi-Fi settings to nearby receivers. For encrypted v2 use a device-specific
setup key and a phone app that generates a fresh IV. CedarMAC rejects the
legacy fixed-IV mode covered by [CVE-2024-53845](https://github.com/espressif/esp-idf/security/advisories/GHSA-wm57-466g-mhrr).

The optional [Bluetooth test builds](docs/integration.md#bluetooth-le)
also postdate the review. They enable the ESP-IDF controller and host
stack. The register's Bluetooth exclusions apply to the three original
Wi-Fi builds.

## Private reports

Email [cedar32@nuclearcat.com](mailto:cedar32@nuclearcat.com) with the
CedarMAC revision, ESP-IDF version, target and a description of the problem.
Leave out network names, credentials and private keys.
