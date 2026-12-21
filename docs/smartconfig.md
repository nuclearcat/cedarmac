# SmartConfig on ESP32

**[Tested on two physical M5StickCs](#laptop-and-two-esp32-boards).**
A Linux laptop sent encrypted ESPTouch v2 settings over Wi-Fi and received
the UDP acknowledgment after the ESP32 joined the WPA2 network.

Use a [Linux laptop](#send-from-linux) or a phone on the target 2.4 GHz
network to provision a disconnected ESP32. CedarMAC implements
[ESP-IDF’s SmartConfig API](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_smartconfig.html)
in C. The feature is off by default. It adds no dependency on
`libsmartconfig.a`.

For the [stock ESP-IDF example](idf-compatibility.md#sdk-examples),
enable `CONFIG_CEDARMAC_SMARTCONFIG=y` in the full build. This provides
all seven `esp_smartconfig.h` functions and both [acknowledgment helpers](#controlling-replies)
in `smartconfig_ack.h`. ESPTouch v1, AirKiss and combined mode have
[software tests](#software-tests) only. Provisioning with a phone still
needs verification.

| Sender mode | CedarMAC |
| --- | --- |
| ESPTouch v1 | Supported for IPv4 |
| ESPTouch v2 | Plain or encrypted with mode 2, up to 64 bytes of reserved data |
| Encrypted v2 with a fixed IV | Rejected |
| AirKiss | IPv4 broadcast setup, broadcast and direct replies |
| Combined ESPTouch/AirKiss | Automatically selects ESPTouch v1 or AirKiss |

**Use a disposable test network for plaintext setup.** Nearby receivers
can learn the settings sent by AirKiss, v1 and plain v2. For encrypted setup, use
a device-specific key and a sender that generates a fresh IV. Keep setup
brief and require a local user action to start it.

## Try the example

From the CedarMAC root with ESP-IDF v6.1.1 active, build the
[RAM-only station example](../main/smartconfig_example.c).

```sh
idf.py -B build-smartconfig -D SDKCONFIG="$PWD/sdkconfig.smartconfig" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.smartconfig.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/main/smartconfig_example.c" build
```

The default is **ESPTouch v1**. To change it, run
`idf.py -B build-smartconfig menuconfig`, select **SmartConfig example
protocol** and save. Flashing replaces the application on the selected board.

### Send from Linux

Select **Encrypted ESPTouch v2 with a temporary setup key over USB**
(`CONFIG_CEDARMAC_SC_EXAMPLE_V2=y`). Flash the example and leave the
serial monitor closed.

```sh
idf.py -B build-smartconfig -p /dev/ttyUSB0 flash
python3 tools/esptouch_v2.py -i wlan0 -p /dev/ttyUSB0
```

Replace `wlan0` and the port with your Wi-Fi interface and ESP32.
Connect the laptop to the target 2.4 GHz WPA2-Personal AP first. The
[sender](../tools/esptouch_v2.py) needs `iw` and the Python packages
`cryptography` and `pyserial`. It reads the current SSID and BSSID from
`iw` and prompts for the Wi-Fi passphrase with echo disabled. It never
reads stored passwords or changes your Wi-Fi connection.

The sender resets the example and supplies a fresh 16-character setup
key over a trusted USB cable. Wi-Fi carries the profile. ESPTouch v2
encrypts the password with a fresh IV. The SSID remains visible. Keep
serial captures private. The example uses RAM and waits for a new
setup key after each reset.

Look for `Received ESPTouch v2 acknowledgment`. In USB mode the sender
requires both the board's completion message and a UDP reply on the
selected interface. AP client isolation can prevent that reply.
For a receiver that already has its own setup key, omit `-p` and
enter the matching 16-byte key at the second hidden prompt. In that
mode only the UDP reply is available.

### Send from a phone

Select **ESPTouch v1**, **AirKiss** or **ESPTouch v1 or AirKiss**.

1. Flash the selected test board with `idf.py -B build-smartconfig -p PORT flash monitor`.
2. Connect the phone to a 2.4 GHz test AP. Within 90 seconds, start setup
   in the [ESPTouch v1 app](https://github.com/EspressifApp/EsptouchForAndroid)
   or a compatible AirKiss app. The serial prompt shows the enabled modes.
3. Look for `Connected, IPv4 ready, replies sent` and check that the phone
   reports the device. On failure the example stops Wi-Fi. Reset to retry.

The example keeps the profile in RAM and logs progress only. Avoid printing
the provisioning event, including in applications based on the stock SDK example.

## Use in your application

[Add CedarMAC to the project](integration.md#build-from-source), enable
`CONFIG_CEDARMAC_SMARTCONFIG=y` in the full API build and include
`esp_smartconfig.h`. IPv4 is required. Start Wi-Fi in STA or APSTA mode
and register a handler for `SC_EVENT`. In APSTA mode, the phone’s AP
must use the SoftAP’s home channel.

Choose the protocol with `esp_smartconfig_set_type()` before starting.
The default is `SC_TYPE_ESPTOUCH`. For an AirKiss app, select
`SC_TYPE_AIRKISS`. To accept either AirKiss or ESPTouch v1 in one
setup window, use the combined mode.

```c
smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
ESP_ERROR_CHECK(esp_smartconfig_set_type(SC_TYPE_ESPTOUCH_AIRKISS));
ESP_ERROR_CHECK(esp_smartconfig_start(&cfg));
```

The first complete guide selects the protocol, phone and AP. After ten
seconds without progress, discovery resumes with both protocols enabled.
The settings event reports the actual sender in `type`. Combined mode
excludes v2 and rejects requests for encryption. Set
`CONFIG_CEDARMAC_AIRKISS=n` to omit both AirKiss modes. Selecting either
then returns `ESP_ERR_NOT_SUPPORTED`.

In ESP-IDF v6.1.1’s `wifi/smart_config` example built for ESP32 with
`CONFIG_COMPILER_OPTIMIZATION_PERF=y`, enabling AirKiss grew the application
image from 593,568 to 594,976 bytes (+1,408). IRAM, static DRAM and the 616-byte
SmartConfig session allocation were unchanged. Other builds can differ.

For encrypted v2, use **mode 2** on the sender. Pass the matching
16 nonzero key bytes from your application’s secure storage.

```c
static esp_err_t begin_setup(char key[16])
{
    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    cfg.esp_touch_v2_enable_crypt = true;
    cfg.esp_touch_v2_key = key;
    esp_err_t err = esp_smartconfig_set_type(SC_TYPE_ESPTOUCH_V2);
    return err == ESP_OK ? esp_smartconfig_start(&cfg) : err;
}
```

The driver copies the key during start. It rejects missing or short keys,
plaintext fallback and the [legacy fixed-IV format](https://github.com/espressif/esp-idf/security/advisories/GHSA-wm57-466g-mhrr).
The sender controls IV generation. The protocol does not authenticate the
sender. Apply your own policy before joining or saving a profile.

| Event | Application action |
| --- | --- |
| `SC_EVENT_SCAN_DONE` | The passive survey is complete. Keep the phone transmitting. |
| `SC_EVENT_FOUND_CHANNEL` | Wait for the settings. The radio stays on this channel during reception. |
| `SC_EVENT_GOT_SSID_PSWD` | Copy the bounded SSID, password and BSSID fields into `wifi_config_t`. Call `esp_wifi_set_config()` and `esp_wifi_connect()`. For v2, read reserved bytes with `esp_smartconfig_get_rvd_data()` before stopping. |
| `SC_EVENT_SEND_ACK_DONE` | Call `esp_smartconfig_stop()`. This event confirms local sends. Check delivery on the phone. |

CedarMAC releases the scan reservation before the app joins. Replies wait
for association to the indicated BSSID and a station IPv4 address. V1 sends
to the phone on the local subnet and broadcasts. V2 broadcasts on the port
selected by the phone. AirKiss broadcasts the setup token and station MAC
on UDP port 10000. If setup packets from the same phone reach the station
after it joins, CedarMAC also replies directly to that phone on the local
subnet. Keep the app running until confirmation. Client isolation can
prevent delivery.
Account binding and cloud services are outside the SmartConfig API.

Always stop on cancellation or failure. A second start requires a stop,
even after success. `esp_esptouch_set_timeout()` accepts 15–255 seconds
plus the SDK’s 45-second offset and restarts discovery. Use a separate
application timer for a hard limit. Set `esp_smartconfig_fast_mode(true)`
before starting to shorten channel dwell from 200 to 100 ms.

## Controlling replies

Replies start automatically. Most applications only need
`esp_smartconfig_start()` and `esp_smartconfig_stop()`. For code using
[`smartconfig_ack.h`](https://github.com/espressif/esp-idf/blob/v6.1.1/components/esp_wifi/include/smartconfig_ack.h),
call `sc_send_ack_start(e->type, e->token, e->cellphone_ip)` from
`SC_EVENT_GOT_SSID_PSWD` using the received event. A matching explicit
start reuses the active sender and keeps its progress.

`sc_send_ack_stop()` cancels the replies without ending the session or
clearing v2 reserved data. It is safe to repeat. A matching start after
cancellation arms a fresh set of 30 replies. Stop the whole session with
`esp_smartconfig_stop()` when finished. A reply already submitted to
the network stack may still leave the interface.

CedarMAC requires a pending or cancelled acknowledgment in the current
session. With Wi-Fi initialized, a start before the settings event or
after completion returns `ESP_ERR_INVALID_STATE`. A null address, changed
type or token, or a different v1 destination returns `ESP_ERR_INVALID_ARG`.
The v2 and AirKiss destinations follow the rules above.

## Verification

### Laptop and two ESP32 boards

On 21 December 2026 a Linux laptop sent an encrypted ESPTouch v2 profile
to a CedarMAC M5StickC. A second M5StickC ran a stock ESP-IDF v6.1.1
WPA2 SoftAP. The receiver joined, obtained an IPv4 address by DHCP and
finished sending replies. The laptop received the UDP acknowledgment.
Both confirmations arrived about 16 seconds after the receiver started
listening. The network and setup key were disposable.

In one early trial the receiver heard the channel 6 AP on channel 5
and lost data blocks.
Once the guide identifies an AP, the receiver now checks its beacons and
probe responses for the primary channel. It keeps decoded blocks when
retuning.

<a name="host-and-emulator"></a>

### Software tests

**On the host**, the [receiver tests](../tests/smartconfig_test.c) feed
frames in both directions, check that APSTA stays on the SoftAP channel
and cover stopping midstream, restarting, repeated starts and stale events.

The [offline sender test](../tests/esptouch_sender_test.py) compares all
155 UDP lengths with an [Android test vector](../tests/esptouch_vectors.h).

```sh
./tests/run.sh
python3 tests/esptouch_sender_test.py
```

**For firmware regression tests**, run the [test application](../tests/smartconfig/main/app.c) in
[ESP Emulator 1.6.0](https://github.com/espressif/esp-emulator/releases/tag/v1.6.0).
This uses a virtual AP and generated sender traffic. It requires no boards.

```sh
python tests/smartconfig/run.py --emu /path/to/esp-emu --sdk-example
```

The optional `--sdk-example` check requires an unmodified ESP-IDF
checkout. It boots `wifi/smart_config` on stock and on CedarMAC with
`CONFIG_CEDARMAC_SMARTCONFIG=y`. Both reach `Scan done`. The SDK
example receives no profile during this check.

The tests supply synthetic phone frames using packet sizes from
[Espressif’s Android sender](https://github.com/EspressifApp/EsptouchForAndroid/tree/370face1de6f22bfd9fc70abfc9e31d13c228d56)
and [Tencent Cloud’s AirKiss sender](https://www.npmjs.com/package/qcloud-iotexplorer-appdev-plugin-wificonf-airkiss/v/3.0.118).
The test application exercises AirKiss, v1, encrypted v2 and both outcomes
of combined mode with open and WPA2 virtual APs.
The open AP covers DHCP, event order and UDP replies, including AirKiss
with and without a continuing phone transmission. Each of five runs
produced 30 broadcasts and one completion event. Three also produced
30 direct replies. A separate stock check posted synthetic settings
events on three boots.
For v1, v2 and AirKiss, start returned `ESP_OK` with the event data and
`ESP_ERR_INVALID_ARG` with a null address. Repeated stops completed.

The virtual WPA2 AP covers key installation and association. Its
protected receive trailers differ from ESP32 DMA. We verified DHCP and
the UDP reply over WPA2 in the [two-board test](#laptop-and-two-esp32-boards).
[Phone tests](../TODO.md#-hardware-validation) remain open.
