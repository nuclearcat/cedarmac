# ESP-NOW on Linux and OpenWrt

This standalone C program lets a Linux computer or an OpenWrt router send
and receive ESP-NOW messages. You can use **two Linux radios**, or pair
one with an [ESP32](../../docs/espnow-openwrt.md). The Linux side needs
no ESP-IDF, Python, USB connection or Wi-Fi association.

Use a 2.4 GHz adapter **with its antenna connected**. The driver must
support radiotap monitor reception and, for sending,
[monitor transmission](https://docs.kernel.org/networking/mac80211-injection.html).
Use the same channel on both ends. This tool handles one unicast peer at
a time, sends v2 payloads of 1–1,470 bytes and receives v1 and v2.
Messages are **unencrypted and unauthenticated**. Use test data only.

| Starting point | Command |
| --- | --- |
| Monitor already up on Linux or OpenWrt | `espnow MONITOR PEER_MAC [ping]` |
| Running OpenWrt AP on channel 1–11 | `run.sh AP_INTERFACE PEER_MAC [ping]` |

## Linux computer

From the repository root, build with a native C compiler, Linux headers
and Make. You also need `iw` and `ip` for radio setup. The separate output
directory keeps the computer and OpenWrt binaries apart.

```sh
make -C tools/espnow OUT="$PWD/build-espnow-linux"
iw dev
```

Choose a spare radio. For example, if `iw dev` shows `phy#1`, check for
`monitor` in `iw phy phy1 info`. Replace `phy1` below with that radio
and `1` with the peer's channel. Use a new interface name. If you already
have a monitor on the correct channel, use its name in the examples.

```sh
sudo iw phy phy1 interface add now0 type monitor flags none
sudo ip link set dev now0 mtu 1600
sudo ip link set dev now0 up
sudo iw dev now0 set channel 1 HT20
iw dev now0 info
```

Check the `addr` and `channel` lines. The 1,600-byte MTU fits the largest
frame with its headers. If setting the channel reports `Device or resource busy`,
another interface on that radio may still be up, even if disconnected.
Use a free radio or stay on the existing channel. Avoid retuning your
management link.
The [Linux iw guide](https://wireless.docs.kernel.org/en/latest/en/users/documentation/iw.html#adding-interfaces-with-iw)
describes virtual interfaces.

## OpenWrt router

[Build and copy the OpenWrt files](../../docs/espnow-openwrt.md#build-and-copy-the-router-program).
Copy them again after a reboot when using `/tmp`. Run the examples in
a root shell on the router. Use `iw dev` to find the running 2.4 GHz AP,
here `phy1-ap0`. The wrapper creates a monitor on the AP's channel and
removes it on exit. It tries active monitor mode first and falls back
to sharing the AP's address. It does not change the AP configuration.

```sh
iw dev phy1-ap0 info
/tmp/cedar-now/run.sh phy1-ap0 02:00:00:00:00:01 </dev/null
```

This prints the mode, channel and local address, then exits without
sending. For example, `MONITOR shared 1` and `READY 020000000002` mean
channel 1 and local MAC `02:00:00:00:00:02`.

**Without an AP**, use the Linux monitor setup above on a spare OpenWrt
radio, omitting `sudo` as root. In the examples below, replace
`/tmp/cedar-now/run.sh phy1-ap0` with `/tmp/cedar-now/espnow now0`.
Remove that monitor yourself when finished.

## Receiver and sender examples

The same command handles both roles. **Pass the other device's MAC**.
Replace these example addresses with your own. The receiver accepts
only messages from that peer addressed to its own `READY` MAC.

| Device | Local MAC | Peer MAC to pass on this device |
| --- | --- | --- |
| Linux computer, `now0` | `02:00:00:00:00:01` | `02:00:00:00:00:02` |
| OpenWrt router, `phy1-ap0` | `02:00:00:00:00:02` | `02:00:00:00:00:01` |

### Linux receiver and OpenWrt sender

On the computer, start the receiver first. Wait for `READY` and leave
the terminal open without typing.

```sh
sudo ./build-espnow-linux/espnow now0 02:00:00:00:00:02
```

On the router, send the five bytes of `hello` as one hex line.

```sh
printf '%s\n' 68656c6c6f | /tmp/cedar-now/run.sh phy1-ap0 02:00:00:00:00:01
```

The router prints `QUEUED 5`. Check that the computer prints
`RX 68656c6c6f`. Press Ctrl+D on the computer to finish.

### OpenWrt receiver and Linux sender

On the router, start the receiver and wait for `READY`.

```sh
/tmp/cedar-now/run.sh phy1-ap0 02:00:00:00:00:01
```

On the computer, send the two bytes of `OK`.

```sh
printf '%s\n' 4f4b | sudo ./build-espnow-linux/espnow now0 02:00:00:00:00:02
```

Expect `QUEUED 2` on the computer and `RX 4f4b` on the router. Press
Ctrl+D on the router to close the receiver and remove its monitor.

### Keep both ends open

Run the two receiver commands at the same time. Type a hex line at
either end and press Enter to send. Each line contains one payload with
two hex digits per byte, without spaces or a `0x` prefix. End of input
closes the program, so keep stdin open to receive replies. A one-line
pipe only queues a send. `QUEUED` alone cannot establish delivery.

With the [ESP32 ping responder](../../docs/espnow-openwrt.md#try-a-round-trip-without-usb-control)
as the peer, append `ping` to either receiver command using the ESP32's
MAC. Only a matching `PONG` counts as a successful round trip. The Linux
console itself does not automatically reply to pings.

## Clean up the computer

Remove only the monitor you created for this test.

```sh
sudo iw dev now0 del
```
