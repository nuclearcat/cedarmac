# ESP-NOW on the original ESP32

CedarMAC implements the
[ESP-NOW frame format](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_now.html)
in [C](../main/now_frame.c). The [peer table](../main/now.c) implements
the public declarations in ESP-IDF v6.1.1's `esp_now.h`.
The CedarMAC link check excludes Espressif's Wi-Fi MAC, supplicant
and ESP-NOW libraries. The [second-board reference](../tests/espnow_peer/)
is a separate ESP-IDF project that uses Espressif's driver.

## Two-board test

Use two ESP32 boards you control. The commands below assume 4 MB flash,
DIO and two USB serial adapters. With ESP-IDF activated in the project root,
check the ports with `python -m serial.tools.list_ports -v` and confirm the
target of **each** flash command. Both applications replace the existing
firmware on their respective boards.

```sh
cedarmac_now_build() {
    idf.py -B build-now -D SDKCONFIG="$PWD/sdkconfig.espnow" \
        -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.espnow.defaults" "$@"
}
cedarmac_now_build build
cedarmac_now_build -p /dev/ttyUSB0 -b 115200 flash
idf.py -C tests/espnow_peer -p /dev/ttyUSB1 -b 115200 flash
python tests/espnow_pair.py --cedar /dev/ttyUSB0 --reference /dev/ttyUSB1
```

The standalone firmware uses the station address on channel 6 by default.
Set `CONFIG_CEDARMAC_NOW_CHANNEL` in `cedarmac_now_build menuconfig` to
select a different channel from 1–11. The reference peer can follow the
test channel before pairing. Neither board joins an access point.

On an original M5StickC with no attachments, the optional
`CONFIG_CEDARMAC_STICKC_QUIET` setting is available in the CedarMAC build.
The equivalent reference option is `CONFIG_CEDARMAC_PEER_STICKC_QUIET`.
Use these only with the [supported hardware](sleep.md) and DIO flash.

The [pair checker](../tests/espnow_pair.py) resets both boards and
binds one peer over each USB cable. It sends deterministic messages in
both directions and checks the radio ACK, application delivery, exact
length and every payload byte. Each round covers 13 sizes, including
250, 251 and 1,470 bytes. The checker tests clear unicast, encrypted
unicast and a second pair of fresh keys. Between encrypted sessions
it supplies different LMKs and checks that MAC acknowledgment does
not result in application delivery. Use `--rounds 6` for 468 messages.
Add `--rates` to check another 78 encrypted messages at 6 Mbit/s
and HT20 MCS0 with both guard intervals. Each receiver checks the
observed PHY rate.
It prints only test milestones, removes the peers and resets both boards.
The raw serial ports carry device addresses and temporary keys.
Keep the cables and any serial captures private.

### Board results

Two M5StickC boards with ESP32-PICO-D4 chips completed
`--rounds 6 --rates` with 546 verified deliveries. Neither application
received the mismatched-key test messages. An earlier short run lost
an ACK for a 1,250-byte protected message. The checker stops on a
missing acknowledgment or payload.

With the same USB test endpoint attached to the WPA2 station, 156
messages passed alongside 120 of 120 laptop ping replies. The SoftAP
alone also passed 156 messages. With both Wi-Fi roles active the AP
interface passed 156 messages and the station returned 119 of 120
pings. A repeat passed 312 messages and 120 of 120 pings. These are
functional checks on one pair of boards. Broadcast, multiple simultaneous
peers and v1 reception have host coverage only.

## Using the API

In a standalone application, call `cedarmac_esp_now_start(channel)`
before `esp_now_init()`. Replace the USB example in
[main.c](../main/main.c) with your application. In station, SoftAP and
combined builds, enable `CONFIG_CEDARMAC_ESPNOW`, call the usual CedarMAC
start function, then call `esp_now_init()`. Send only after the selected
network interface is active. Station association or the AP fixes the
channel. ESP-NOW keeps the radio awake until deinitialization.

| Operation | CedarMAC behavior |
| --- | --- |
| Peers | Add, modify, delete, query or enumerate up to 20 peers. Enumeration skips broadcast. Up to six peers can use CCMP. |
| Sending | Register a peer before sending. Channel zero follows the home channel. An explicit channel must match. The default rate is 1 Mbit/s. Per-peer rates cover 802.11b/g and one-stream HT20. |
| Broadcast | Add the all-ones address as a clear peer. Passing `NULL` to `esp_now_send` sends to every registered peer. Broadcast has no receiver ACK. |
| Messages | Receive v1 and v2. Send v2 with up to six vendor elements. Keep messages at or below 250 bytes for older peers. |
| Callbacks | Register or remove send and receive callbacks. They run on the radio task without the peer lock. Copy any data you need before returning. |
| Queue | Eight pending requests, each with one owned payload copy. Wait for the send callback before deleting or modifying a busy peer. |
| Power and channels | The continuous wake window is supported. Shorter windows, off-channel transmissions and remain-on-channel operations return `ESP_ERR_NOT_SUPPORTED`. |

Each send callback includes addresses, interface, configured rate and
completion status. The raw transmit buffer is unavailable. The send status
indicates a MAC result. Applications that need delivery confirmation should
check a reply from their peer.

## Keys

Set a 16-byte PMK with `esp_now_set_pmk` before adding an encrypted
peer. Provision the same PMK on both devices and a distinct 16-byte LMK
per pair. CedarMAC requires an explicit PMK. Store and provision both
keys privately. Encrypted broadcast is unsupported.

The [key adapter](../components/cedarmac_wpa/now_key.c) uses hostap AES
to encrypt the LMK under the shared PMK for the hardware key table.
An independent per-session key wraps the peer table's LMKs in RAM.
This does not defend against a reader of all device memory. The
original ESP32 MAC handles CCMP and integrity checking. Key entries
19–24 and transmit slot 3 are separate from station and AP traffic.

The driver checks protected packet numbers per peer and rejects
unprotected messages from a peer configured for encryption.
It tracks clear duplicates separately. A radio reset loses this state.
Use fresh keys for new sessions, including after a reboot. Clear traffic
provides no authentication, even when a received address matches a peer.
