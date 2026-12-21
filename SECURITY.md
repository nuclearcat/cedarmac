# CedarMAC Wi-Fi security checks

**15 CVE references across the ESP32 Wi-Fi functions CedarMAC replaces.**
The [register](docs/cve-status.md) links each one to the evidence collected
on 21 December 2026.

| Wi-Fi function | IDs | Evidence |
| --- | ---: | --- |
| [Wi-Fi MAC](docs/cve-status.md#wi-fi-mac) | 7 | Association policy, fragmentation and A-MSDU delivery. |
| [ESP-NOW](docs/cve-status.md#esp-now) | 1 | All supported v1 and v2 lengths on the host, 5,880 v2 deliveries over the air. |
| [Driver key installation](docs/cve-status.md#driver-key-installation) | 6 | Packet counters, renewal, roaming and key removal. |
| [SmartConfig](docs/cve-status.md#smartconfig) | 1 | The optional ESPTouch v2 receiver rejects fixed-IV encryption. |

We checked [which stock libraries provide these functions](docs/cve-status.md#build-evidence)
and tested CedarMAC on the host and [two ESP32 boards](docs/cve-status.md#radio-tests).
The radio tests cover ordinary operation. [Encrypted ESPTouch v2 passed
on two physical M5StickCs](docs/smartconfig.md#laptop-and-two-esp32-boards).
A Linux laptop sent the profile and received the UDP acknowledgment.
Testing with a phone remains open.
See the [verification limits](docs/cve-status.md#more-evidence-needed).

The scope ends at the replaced Wi-Fi functions. It excludes silicon,
boot security, the rest of ESP-IDF and the PHY and RTC binaries that
CedarMAC still uses.

## Private reports

Email [cedar32@nuclearcat.com](mailto:cedar32@nuclearcat.com) with the
CedarMAC revision, ESP-IDF version, target and a description of the problem.
Leave out network names, credentials and private keys.
