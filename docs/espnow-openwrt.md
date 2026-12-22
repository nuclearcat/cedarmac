# ESP-NOW between OpenWrt and one ESP32

For a Linux computer or two Linux radios, see the
[standalone sender and receiver examples](../tools/espnow/README.md#receiver-and-sender-examples).
The examples below use the router's radio and an ESP32.

The [OpenWrt program](../tools/espnow/) sends and receives **cleartext
unicast** on the channel of a running 2.4 GHz AP. The ESP32 does not join
the AP. Both ends use the [CedarMAC frame codec](../components/cedarmac/now_frame.c)
when running CedarMAC firmware. The router also works with a stock ESP-IDF
peer. It sends ESP-NOW v2 payloads of 1–1,470 bytes and accepts v1 and v2.
Use test data only. Neither the peer address nor a matching reply
authenticates the sender. This tool has no CCMP support.

## Build and copy the router program

Use the OpenWrt toolchain for your router. From the repository root, set
`STAGING_DIR` to the unpacked toolchain directory and adjust the compiler
path for your target. This example uses OpenWrt 24.10.5, ramips/mt7620.
The router needs `iw`, `ip`, a mac80211 driver with monitor RX and TX, and
permission to create an interface and open a packet socket. No additional
router library is required.

```sh
export STAGING_DIR=/path/to/unpacked-openwrt-toolchain
toolchain="$STAGING_DIR/toolchain-mipsel_24kc_gcc-13.3.0_musl"
make -B -C tools/espnow CC="$toolchain/bin/mipsel-openwrt-linux-musl-gcc" LDFLAGS=-s
router=root@router
ssh "$router" 'iw dev'
ssh "$router" 'umask 077; mkdir /tmp/cedar-now'
scp -O build-espnow/espnow build-espnow/run.sh "$router":/tmp/cedar-now/
```

Use a new directory for the first copy. Recopy after a router reboot. The
[wrapper](../tools/espnow/run.sh) adds a temporary monitor to the AP's
radio and removes it on exit. Only the monitor gets a 1,600-byte MTU
to fit a 1,544-byte action frame plus the 10-byte radiotap header.
The wrapper leaves the AP's channel, MTU and UCI configuration alone.

## Try a round trip without USB control

Select the 2.4 GHz AP from `iw dev` and use an ESP32 you can reflash.
With ESP-IDF active, get its station MAC from `esptool` or the test
firmware's `PAIR READY` line. Replace the example addresses and port.
Open the monitor once with closed input to learn its channel and address.

```sh
port=/dev/ttyACM0
esptool --chip esp32 -p "$port" read-mac
esp=02:00:00:00:00:03
ap=phy1-ap0
ssh -T "$router" "/tmp/cedar-now/run.sh $ap $esp" </dev/null
```

For example, `MONITOR shared 1` and `READY 020000000002` mean channel 1
and router address `02:00:00:00:00:02`. Use the reported values below.
This **replaces the selected board's firmware**. The optional
`CEDARMAC_NOW_PING_PEER` setting binds the peer on every boot. For the
ordinary USB-controlled test endpoint, omit it in a fresh build directory.

```sh
dir="$PWD/build-now-openwrt"
mkdir -p "$dir"
printf 'CONFIG_CEDARMAC_NOW_CHANNEL=1\n' > "$dir/channel.defaults"
idf.py -B "$dir" -D SDKCONFIG="$dir/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.espnow.defaults;$dir/channel.defaults" \
    -D CEDARMAC_NOW_PING_PEER=020000000002 -p "$port" flash
ssh -T "$router" "/tmp/cedar-now/run.sh $ap $esp ping"
```

The firmware answers a 12-byte `PING` request with `PONG` followed by
the same eight random bytes. The command prints the round-trip time and
exits successfully only if it receives that exact reply within two
seconds. The board needs power but no serial controller after flashing.

Omit `ping` and keep stdin open to use the router as a peer for your own
application. Each input line is one hex payload, for example `0001ff`.
`QUEUED 3` means the local socket accepted three bytes. Received payloads
appear as `RX` followed by hex. EOF closes the socket. The program filters
for the selected peer, rejects protected frames and frames marked with
a bad FCS, and suppresses repeats of the last 32 ESP-NOW random values.

To try the hex console with the supplied responder, run
`ssh -T "$router" "/tmp/cedar-now/run.sh $ap $esp"` and enter
`50494e4700010203fcfdfeff`. Expect `QUEUED 12` followed by
`RX 504f4e4700010203fcfdfeff`. Press Ctrl+D to finish.

## Try each role by hand

Use the ESP32 firmware above with the router's MAC set at build time.
In a separate terminal, open the ESP32's serial port at 115200 baud.
For example, with pySerial installed and the correct port selected, run

```sh
python -m serial.tools.miniterm --eol LF /dev/ttyACM0 115200
```

The serial terminal lets you trigger or inspect the ESP32 side. The
router runs independently. Run the SSH commands in the original shell
with the same `router`, `ap` and `esp` variables as above.

### OpenWrt receiver and ESP32 sender

Start the receiver and leave its input open.

```sh
ssh -T "$router" "/tmp/cedar-now/run.sh $ap $esp"
```

After `READY`, type `T2a0004` in the **ESP32 serial terminal** and press
Enter. This asks the test application to send four bytes with test ID
`0x2a`. Expect `RX 2a0f6045` in the router terminal. On the tested router
the board printed `PAIR TX 0` because it received no MAC ACK. Press
Ctrl+D in the router terminal to stop listening.

### OpenWrt sender and ESP32 receiver

Send the same four bytes back to the board.

```sh
printf '%s\n' 2a0f6045 | ssh -T "$router" "/tmp/cedar-now/run.sh $ap $esp"
```

The router prints `QUEUED 4` and exits. Check for `PAIR RX 1 42 4 0` on
the board. The fields mean a valid pattern, test ID 42, four bytes and
rate index 0 (1 Mbit/s). This test firmware checks a specific byte pattern.
Use your own ESP32 receive callback for arbitrary application data.
Exit miniterm with Ctrl+] before running the USB test below.

## Verify both directions over USB

The [test runner](../tests/espnow_openwrt.py) resets the board, pairs it
with the router and checks each direction independently. The board
checks the receive address, length, byte pattern and 1 Mbit/s rate.
The host compares the router's received payload byte for byte. It counts
ESP32 transmit acknowledgments separately. Run one check at a time.

```sh
python tests/espnow_openwrt.py --host "$router" --ap "$ap" --port "$port" --role cedar --rounds 6
```

Add `--length-sweep` with one round for every v2 payload size. To use
the stock [ESP-IDF reference firmware](../tests/espnow_peer/), flash
that project instead and pass `--role idf`. The runner tunes the stock
peer before pairing. The standalone CedarMAC firmware uses the channel
selected at build time. Both tests require a known SSH host key and
noninteractive login. A reset at the end restores the boot settings.

## Radio results

On a ZBT-WE826 (16M), OpenWrt 24.10.5, kernel 6.6.119 and
`rt2800_wmac` on channel 1 HT20, `iw` rejected `flags active` with
`Not supported (-122)`. The wrapper tries that mode first. In the
tested fallback (`shared`) the monitor used the AP MAC. Linux
[mac80211](https://docs.kernel.org/networking/mac80211-injection.html)
transmitted the frames. Both APs stayed up.

| ESP32-PICO-V3-02 firmware | Test | Router to ESP32 | ESP32 to router | ESP32 sends ACKed |
| --- | ---: | ---: | ---: | ---: |
| Stock ESP-IDF v6.1.1 | 3 × 13 sizes | 39/39 | 39/39 | 0/39 |
| CedarMAC | 6 × 13 sizes | 78/78 | 78/78 | 0/78 |
| CedarMAC | 1–1,470 bytes | 1,470/1,470 | 1,470/1,470 | 0/1,470 |

The same board returned 10/10 standalone pings in 4–14 ms. A separate
stock test saw no MAC ACK at 1 Mbit/s, 6 Mbit/s or HT20 MCS0 with either
guard interval, even with the monitor removed. The receiving application
can get the message while the ESP32 reports send failure. Use an
[application reply](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32/api-reference/network/esp_now.html#send-esp-now-data)
to verify delivery. Other radios and the active-monitor path are untested.
