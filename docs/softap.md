# SoftAP on the original ESP32

SoftAP creates a local 2.4 GHz network. A phone or laptop can obtain an IPv4
address and reach the board at [http://192.168.4.1/](http://192.168.4.1/).
There is no uplink, NAT or client-to-client forwarding. The station and AP
are separate firmware builds. The board runs one role at a time.

## Build a private AP

Run these commands in Bash from the repository root. The example assumes
the [ESP-IDF setup](../README.md#build-and-run) and an adjacent ESP-IDF tree.

```sh
. ../esp-idf/export.sh
umask 077
python3 tools/configure.py --softap --channel 6

cedarmac_ap_build() {
    idf.py -B build-softap -D SDKCONFIG="$PWD/sdkconfig.softap" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.softap.defaults" "$@"
}
cedarmac_ap_build build
cedarmac_ap_build -p /dev/ttyUSB0 -b 115200 flash
```

Enter a new AP name and a separate passphrase when prompted. The tool accepts
1–32 printable UTF-8 bytes for the SSID and 8–63 printable ASCII characters
for a passphrase. A 64-digit hexadecimal PSK also works. The prompts disable
echo. Entering the name at the prompt keeps it out of shell history.

The [configuration tool](../tools/configure.py) stores the AP name, channel
and 32-byte key in the owner-only file `softap.local.h`. It leaves
`wifi.local.h` alone. **Keep both files, build trees and firmware images
private.** The key is sufficient to join the network and can be recovered
from unencrypted flash. A WPA2 AP build with no AP profile fails. It never
borrows the station profile or silently starts an open network.

The shell function selects [SoftAP defaults](../sdkconfig.softap.defaults),
an independent `sdkconfig.softap` and a separate build directory. Use the
same function for each AP command, including `cedarmac_ap_build menuconfig`.
After changing the SSID, channel or key, rerun the configuration tool with
`--softap`, then rebuild and flash the AP.

## Settings

Open **CedarMAC Wi-Fi test** in menuconfig. The supplied AP defaults set
`CONFIG_CEDARMAC_SOFTAP=y`. Ordinary station builds leave it disabled.

| Setting | Default | Behavior |
| --- | --- | --- |
| `--channel` | 6 | Use a permitted channel from 1 through 11. |
| `CONFIG_CEDARMAC_AP_CLIENTS` | 4 | Limit the AP to 1–4 simultaneous clients. |
| `CONFIG_CEDARMAC_AP_WMM` | On | Offer Wi-Fi Multimedia (WMM) and use QoS data with clients that opt in. |
| `CONFIG_CEDARMAC_AP_HT20` | On with WMM | Offer single-stream 802.11n on the primary 20 MHz channel. |
| `CONFIG_CEDARMAC_AP_PAGE` | On | Serve one static page at the AP address on port 80. Disable it for a DHCP-only connectivity check. |
| `CONFIG_CEDARMAC_AP_HIDDEN` | Off | Omit the name from beacons and respond only to probes for the exact name. |
| `CONFIG_CEDARMAC_AP_OPEN` | Off | For isolated tests only. Anyone in range can join and traffic is unencrypted. |

With the open option enabled, `CONFIG_CEDARMAC_AP_SSID` and
`CONFIG_CEDARMAC_AP_CHANNEL` select the public test name and channel.
The build ignores any private AP profile. With a hidden AP, enter the name
manually on the client. Directed probes, responses and association traffic
can reveal the name on the air. Hiding it adds no access control.

## Phone test

Close any serial monitor. With the local page enabled, start the checker
before connecting the phone. It resets the ESP32 and waits up to 180 seconds.

```sh
python tests/softap_serial.py -p /dev/ttyUSB0 --security wpa2 --reconnect
```

1. After **AP ready**, join the new network and accept the no-internet warning.
2. Open [http://192.168.4.1/](http://192.168.4.1/) over Wi-Fi. Use HTTP.
   The page should show **CedarMAC connected**.
3. Disconnect, reconnect, and reload the page. A second page request on
   the first association does not count as a reconnect.

The [checker](../tests/softap_serial.py) verifies AP startup, beacon activity,
association, authorization, DHCP and a served page. A client may reuse its
lease after reconnecting. The test assumes one client and prints only
milestones. Use `--security open` for an explicit open test or omit
`--reconnect` for a single visit. With the page disabled, check the DHCP
lease on the client and ping `192.168.4.1` directly.

To return to the existing station profile and build directory, run
`idf.py -p /dev/ttyUSB0 -b 115200 flash` from the project root.

## How it works

- [The radio task](../main/softap_radio.c) uses the ESP32 SoftAP MAC
  address for the receiver and BSSID filters. It connects to the
  [ESP-NETIF](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_netif_programming.html)
  AP interface and lwIP DHCP server. [The page](../main/softap_page.c)
  has no administration controls or credential fields.
- [The AP](../main/softap.c) sends a beacon every 100 time units
  (102.4 ms). Every beacon is a DTIM. It handles probe, authentication,
  association, reassociation and departure frames. A traffic indication
  map advertises buffered frames to sleeping clients. PS-Poll retrieves
  one frame at a time. Unicast queues hold up to four frames per client,
  with a separate four-frame group queue.
- [The authenticator](../components/cedarmac_wpa/ap_auth.c) uses the
  hostapd sources shipped in the [pinned Hostap release](../README.md#source-dependency).
  In WPA2 mode, clients must complete the four-way handshake before
  exchanging normal data. Each has a distinct CCMP pairwise key slot.
  Hostapd schedules group key renewal hourly and after a client leaves.
- Authentication entries expire after 5 seconds without association.
  The handshake has a 12-second timeout. An online client with no received
  traffic for five minutes releases its slot. The AP keeps its own radio
  awake. Station HT, aggregation, modem sleep and iPerf settings do not
  apply to the AP.
- [Rate control](../main/tx_control.c) keeps a separate retry sequence
  for each client. Legacy unicast payloads start at the fastest advertised
  rate up to 24 Mbit/s. After 32 frames, at least 26 first-attempt ACKs
  move the target up one supported rate, and fewer than 20 move it down.
  Two exhausted frames trigger an earlier step down. Retries use slower
  supported rates down to 1 Mbit/s. Management, EAPOL and group traffic
  stay at 1 Mbit/s. A new association starts with fresh feedback.

The build checks the linker map for the AP, authenticator and local hardware
driver, and rejects Espressif Wi-Fi MAC and supplicant archives. The radio
still uses `libphy.a` and `librtc.a`. To repeat the link check,
run the following command.

```sh
cmake -DSOFTAP=ON -DMAP=build-softap/esp32-wifi-test.map -P cmake/verify_wifi.cmake
```

### Traffic priorities

The AP advertises [WMM parameters](../main/wmm.c) in beacons and probe
responses. It confirms WMM in the association response when a client
requests it. Group traffic, key exchanges and clients without WMM keep
legacy framing. Each WMM client has a separate sequence counter for each
traffic identifier (TID).

The AP maps the top three bits of IPv4 or IPv6 traffic class, or the
priority of a VLAN tag, to the [ESP-IDF access categories](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-guides/wifi-driver/wifi-mac-protocols.html#wi-fi-qos).
Priorities 6 and 7 select voice, 4 and 5 video, 0 and 3 best effort,
and 1 and 2 background. Each class uses its own contention settings.
Ready data frames share one hardware queue. Up to three higher-priority
frames can pass the oldest eligible data frame. The AP sends one frame
per access and leaves U-APSD and admission control disabled.

Add `--require-wmm` to the [phone test](#phone-test) to require an
acknowledged QoS transmission before each page visit.

### HT20

Clients that request both WMM and HT can use MCS 0–7 with a short guard
interval when supported. The AP selects a starting rate up to MCS 3
within each client's receive mask. Retries use the long guard interval
and fall back to legacy rates. Non-HT clients can use the same network.
The AP advertises mixed operation while they are associated.

The AP accepts A-MSDUs and verifies each subframe's source and destination
before passing data to lwIP. It uses individual ACKs and declines Block
ACK requests. The station's HT40 and A-MPDU options do not apply to AP
traffic.

Run the following check with an HT20-capable phone. It requires an
acknowledged QoS frame, acknowledged HT20 transmission and delivered HT20
data from the same client on each association, plus DHCP and both page
visits.

```sh
python tests/softap_serial.py --require-ht --reconnect
```

## Verification

The board tests used an ESP32-PICO-D4 with 4 MB flash, ESP-IDF v6.1.1,
WPA2-CCMP on channel 6 and a four-client limit.

| Test | Result |
| --- | --- |
| Visible AP, firmware sources from `4e95e62` | A phone associated twice, received a DHCP lease each time and displayed the page before and after reconnecting. |
| Hidden AP, firmware sources from `6f2e7f6` | A fresh temporary name was absent from ordinary discovery. A directed laptop probe found the AP on channel 6 and reported WPA2. The ESP32 recorded probe responses. |
| WMM and HT20 on the M5StickC | A laptop observed WMM, HT capabilities, a single primary channel and CCMP. A phone joined three times. The ESP32 issued three leases, acknowledged traffic in both directions and served the page on two separate connections. The phone displayed it before and after reconnecting. |
| Open AP | Built with a one-client limit and the page disabled. Tested in memory. |

In the HT20 run the first acknowledged QoS transmission on each link
used MCS 3 with short GI (28.9 Mbit/s PHY rate). The first delivered
HT frame used MCS 7, 3 and 7 respectively. The board scheduled 978
beacons in about 101 seconds. Across all traffic, 50 of 1,646 completed
attempts ended in an unconfirmed transmission, including failures before
the first phone joined. This counter includes discovery traffic.

Run `./tests/run.sh` for [station-to-AP tests in memory](../tests/softap_test.c).
They cover four open clients, simultaneous protected clients, wrong keys,
replay and integrity checks, group key changes after departure, power-save
delivery, mixed 11b/g/n rates, slot reuse and reconnects. Multi-client
radio operation and a full hidden AP connection still need on-board tests.
