# CedarMAC hardware tests

We flash CedarMAC onto M5StickC and M5StickC Plus2 boards and use the
ESP32’s built-in 2.4 GHz radio. In the [paired Wi-Fi tests](docs/api.md#two-board-wi-fi-test),
a computer controls the boards over USB. The boards exchange Wi-Fi frames
over the air. Depending on the test, the peer runs stock ESP-IDF or CedarMAC.

With one ESP32, try the [passive scan](docs/api.md#try-a-passive-scan)
without credentials. With two, try [ESP-NOW delivery](docs/espnow.md#two-board-test)
without a router. Both procedures replace the firmware on the selected boards.

## Over-the-air results

Each link gives the setup and results for that test. The runs span
different firmware revisions.

| Test | What happened on hardware |
| --- | --- |
| [ESP-IDF station example](docs/api.md#esp-idf-station-example) | An M5StickC ran Espressif’s unchanged station source with CedarMAC. It joined a second board’s stock WPA2 AP, reconnected after an AP restart and answered five pings on each connection. |
| [WPA3 and WPA2](docs/api.md#wpa3-and-wpa2-joins) | Two M5StickCs swapped station and AP roles. The full run returned 180/180 pings across 12 SAE and six WPA2 joins. An earlier run lost one ping. |
| [SoftAP and simultaneous station mode](docs/softap.md#verification) | A phone obtained a lease and opened the ESP32’s web page while the station answered 120/120 pings from a laptop. |
| [APSTA with IPv4 NAT](docs/softap.md#ipv4-routing-and-nat) | A stock ESP32 client retained its DHCP address, resolved names and received 10/10 upstream gateway replies before and after the relay reconnected. |
| [IPv4 relay without WDS or NAT](examples/ipv4_relay/README.md#tested-on-two-m5stickcs) | Across two joins and DHCP renewals, a laptop received 10/10 ping replies from each board, 6/6 discovery replies and two successful TCP echoes from the client. |
| [Relay management and OTA](docs/softap.md#relay-management-and-ota) | The relay received 64 KiB over TCP from the upstream LAN. A separate two-board HTTPS update test verified rollback and a confirmed reboot. |
| [Four-address Wi-Fi (WDS)](docs/wds.md#two-board-radio-test) | A CedarMAC SoftAP and station exchanged pings over WPA2 using three separate leases before and after a station reboot. Two Ethernet interfaces ran on the station board. |
| [Client isolation](docs/softap.md#two-client-test) | Linux and a stock ESP32 joined a CedarMAC AP. Across four reconnect cycles, client-to-client pings followed the selected isolation policy. |
| [Two SSIDs on one radio](docs/softap.md#openwrt-and-the-stock-esp32) | An OpenWrt client joined each SSID ten times while the stock ESP32 stayed reachable on the other network. |
| [ESP-NOW](docs/espnow.md#payload-length-sweep) | Two boards exchanged every v2 payload length from 1 to 1,470 bytes in both directions, in cleartext and with CCMP. [All 5,880 deliveries passed](docs/cve-status.md#radio-tests). |
| [ESP-NOW with OpenWrt](docs/espnow-openwrt.md) | One ESP32 exchanged clear unicast messages with a Linux userspace peer while the router kept its AP running. The router received the payloads even when the ESP32 reported missing MAC ACKs. |
| [Channel state information](docs/csi.md#two-board-test) | Two M5StickCs passed 80 encrypted CSI test cases. HT40 and STBC layouts have host coverage only. |
| [Ad-hoc Wi-Fi](docs/ibss.md#two-esp32-boards) | Two M5StickCs took turns creating the network and returned all 20 pings. Interoperability with Linux is still open. |
| [SmartConfig](docs/smartconfig.md#laptop-and-two-esp32-boards) | A Linux laptop sent encrypted ESPTouch v2 settings over Wi-Fi. The receiving M5StickC joined the other board’s WPA2 AP, got a lease and acknowledged the laptop over UDP. |
| [Automatic light sleep](docs/sleep.md#automatic-sleep-results-on-the-m5stickc) | The ESP32 recorded CPU sleep entries while keeping its association and DHCP lease. The test measured sleep events and ping delivery. Battery measurements are pending. |
| [TCP and UDP](BENCHMARKS.md#throughput-and-heap) | A stock AP sent data to the same physical station running each driver in turn. The table reports five-run medians, heap use and UDP loss. |

The [OpenWrt comparison](docs/openwrt.md#test-setup) publishes
[per-trial measurements](docs/openwrt-ht20.csv), including dropped replies.
In the [wake recovery test](docs/openwrt.md#recovery-after-a-failed-wake)
the ESP32 deliberately withheld one wake frame per maximum-sleep trial.
Traffic still crossed the radio. The [data](docs/openwrt-wake.csv) mark those trials with
`wake_check=1`.

## What other tests establish

| Test | Scope |
| --- | --- |
| [On-board flash](docs/api.md#test-with-a-disposable-partition) | Two M5StickC Plus2 boards saved and reset profiles across five boots each. Wi-Fi stayed off. |
| [Build and link checks](docs/idf-compatibility.md#link-coverage) | The linker checks which functions an application can use. These checks run without starting Wi-Fi. |
| [Host tests](docs/guide.md#host-tests) | A computer runs driver code with packets, clocks and register values supplied by the tests. |
| [ESP Emulator](docs/idf-behavior.md#results) | The 417-call comparison runs the same application with each driver and a virtual AP to check return values and event order. [SoftAP startup](docs/idf-behavior.md#board-check) and [transmit rates](docs/idf-behavior.md#transmit-rate-on-hardware) also have separate board results. |
| [QEMU](docs/softap.md#ipv4-routing-and-nat) | The APSTA forwarding and NAT tests pass packets through the firmware’s lwIP stack in memory with the radio off. |

## Still to verify

Open checks include [phone provisioning](docs/smartconfig.md#send-from-a-phone),
[plain routing with a static return route](docs/softap.md#ipv4-routing-and-nat)
and the [Ethernet bridge with two wired clients](docs/wds.md#volunteer-hardware-check).
See the [hardware checklist](TODO.md#-hardware-validation) for more.

[Build and test guide](docs/guide.md) · [Board results](docs/api.md#hardware-results) · [Benchmarks](BENCHMARKS.md) · [Features](FEATURES.md)
