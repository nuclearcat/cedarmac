# Extend Wi-Fi to one IPv4 device

Put an ESP32 within range of both your router and a distant sensor. The
sensor joins the ESP32 and gets its **own address on your LAN**. A laptop
can open a connection directly to that address. The ESP32 keeps a second
address for management. No WDS, NAT or port forwarding is required.

```text
Laptop ─── LAN ─── Router )))  ESP32  ))) Sensor
                   DHCP       STA + AP    DHCP client
```

## Try it over USB

Use an ESP32 with 4 MB of flash and a 2.4 GHz WPA2-Personal router on a
fixed channel from 1 to 11. The router must be the DHCP server and default
gateway. It must allow two IP addresses behind one Wi-Fi station and let
LAN devices talk to each other. Both radio links share the same channel.

With ESP-IDF v6.1.1 active, start in the CedarMAC repository root. Replace
the serial port and channel below. Flashing replaces the board's firmware.

```sh
cd examples/ipv4_relay
idf.py -p /dev/ttyUSB0 build flash
python3 provision.py --port /dev/ttyUSB0 --channel 6 --wait-client
```

1. Enter the router's SSID and passphrase at the hidden prompts. Then
   choose a different SSID and passphrase for the ESP32 access point.
2. When **Relay IP** appears, connect the sensor to the new network with
   DHCP enabled. The tool waits up to two minutes for **Client IP**.
3. From the LAN, open the sensor's service at **Client IP**. Use **Relay IP**
   to reach the ESP32 itself. You can omit `--wait-client` and check the
   router's DHCP leases later.

Close any serial monitor before provisioning. The tool resets the ESP32
and sends the network names and derived keys over a trusted USB connection.
They stay in RAM until reset. Run the provisioning command again after a
power cycle.

### Optional discovery

If your device uses UDP broadcast discovery, append `--discovery-port 50123`
to either provisioning command. Replace `50123` with the application's
**destination** port. This enables limited and subnet broadcasts on that
one port in both directions. Unicast replies work normally. Discovery
forwarding defaults to off. Multicast protocols such as mDNS and SSDP
are outside the example's scope.

### Unattended startup

To start without USB after a power failure, run these commands in the
example directory. Add the discovery option here too if needed.

```sh
umask 077
python3 provision.py --save --channel 6
idf.py -p /dev/ttyUSB0 build flash
```

**Keep `relay.local.h`, build files and firmware private.** The saved
profile contains network names and usable WPA2 keys. Git ignores the
header and local build directory. The keys can be read from unencrypted
flash. To return to USB provisioning, remove the header, rebuild and
reflash. Treat older images as sensitive.

## How it works

[CedarMAC's receive callbacks](main/main.c) give the example Ethernet
frames from both Wi-Fi interfaces. The SoftAP DHCP server is stopped.
[The relay](main/relay.c) preserves the client's DHCP identity, asks the
router to broadcast its initial replies and tracks the matching lease.
Once the client uses its address, the ESP32 answers ARP for that address
on the LAN. It forwards IPv4 packets without translating addresses or ports.
The binding expires with the lease and clears on disconnect. After uplink
loss the ESP32 restarts both interfaces so the client can request a fresh lease.

This example handles one DHCP client and unfragmented IPv4 TCP, UDP and ICMP
with standard 20-byte IP headers. Static addresses, IPv6, VLANs and arbitrary
Ethernet traffic need another approach. Use [WDS](../../docs/wds.md) for
Ethernet clients that need their own MAC addresses, or
[IPv4 NAT](../../docs/softap.md#ipv4-routing-and-nat) for outbound access
on a separate subnet. The relay's management address is reachable from the
upstream LAN. [OTA updates](../../docs/softap.md#relay-management-and-ota)
require an updater and partition layout of your own.

## Tested on two M5StickCs

One board ran this example. The other ran a test application using stock
ESP-IDF Wi-Fi. On two joins through a WPA2 router, the client renewed its
lease each time. A laptop on the LAN received 10/10 ping replies from each
board and 6/6 UDP discovery replies from the client. Both incoming TCP
connections transferred 512 bytes each way. With discovery off, test
broadcasts stayed on their originating side.

In a separate test, a saved profile reconnected automatically after an
upstream AP restart. The original M5StickC can switch off unused peripherals
with `idf.py menuconfig` under **IPv4 relay example** before building.
Leave this option off for other boards.
