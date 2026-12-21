# Four-address Ethernet bridge

Four-address Wi-Fi (WDS) carries a station’s own traffic and traffic
from registered Ethernet clients over one association. Each client keeps
its MAC address. The station can have its own DHCP lease for management.

**Tested over the air on [two M5StickCs](#two-board-radio-test).**
The CedarMAC SoftAP issued three distinct leases to the station and two
lwIP Ethernet interfaces on that station. Both boards used their ESP32
radios. A [physical Ethernet adapter and two wired devices](#volunteer-hardware-check)
still need testing, tracked in [CedarMAC #7](https://github.com/nuclearcat/cedarmac/issues/7).

For one Wi-Fi client that needs its own LAN address through an ordinary
router, use the [IPv4 relay example](../examples/ipv4_relay/).
For outbound access from a separate subnet, use
[APSTA with IPv4 NAT](softap.md#ipv4-routing-and-nat).
The WDS station requires `WIFI_MODE_STA`. It cannot simultaneously
offer a SoftAP to act as a transparent Wi-Fi repeater.

## What you need

- A [CedarMAC API build](api.md#build-your-own-application) with
  `CONFIG_CEDARMAC_WDS=y`. Select `WIFI_MODE_STA`. This option defaults
  to off. The station uses ordinary Wi-Fi until configured below.
- A [CedarMAC SoftAP](#configure-the-cedarmac-softap) or a compatible
  AP supporting [four-address stations](https://wireless.docs.kernel.org/en/latest/en/users/documentation/iw.html#using-4-address-for-ap-and-client-mode).
  For hostapd, enable `wds_sta=1` and attach the per-station interface
  to the LAN bridge. Check that the AP driver supports this mode.
  A vendor's “WDS” setting alone does not establish compatibility.
  Use WPA2 or WPA3 Personal with CCMP for pairwise and group traffic.
  Open networks are supported for isolated lab tests.
- An Ethernet adapter that can pass frames addressed to other hosts on
  the upstream LAN. The application owns the Ethernet driver. Use one
  physical path between the two segments to prevent a forwarding loop.

## Configure the CedarMAC SoftAP

Enable `CONFIG_CEDARMAC_WDS=y` and `CONFIG_CEDARMAC_AP_WDS=y`.
Both default to off. Set the primary AP profile with
`esp_wifi_set_config(WIFI_IF_AP, ...)`, register the addresses while
stopped, then call `esp_wifi_start()`.

```c
#include <string.h>
#include "cedarmac.h"

esp_err_t configure_ap_bridge(const uint8_t station[6], const uint8_t clients[2][6])
{
    cedarmac_ap_wds_config_t cfg = {.count = 2};
    for (unsigned i = 0; i < cfg.count; ++i) {
        memcpy(cfg.routes[i].station, station, 6);
        memcpy(cfg.routes[i].client, clients[i], 6);
    }
    return cedarmac_ap_wds_configure(&cfg);
}
```

- Each of the eight entries pairs one Ethernet address with its Wi-Fi
  station. Multiple addresses can share a station and its pairwise key.
  The station’s own address is implicit. The AP rejects duplicate clients,
  invalid unicast addresses and conflicts with local or station addresses.
- Only online stations can use their assigned addresses. The AP checks
  the fourth address before accepting data. It does not learn routes from
  traffic. Other stations continue to use ordinary three-address Wi-Fi.
- The primary SoftAP serves its own IP network in `WIFI_MODE_AP` or
  `WIFI_MODE_APSTA`. [Client isolation](softap.md#client-isolation)
  still governs traffic between associated stations. Enabling WDS on
  the AP side leaves any upstream station connection unchanged.
- Routes live in RAM across stop and start. Pass `NULL` while stopped
  to clear the table. Replacing the AP profile, restoring defaults or
  deinitializing Wi-Fi also clears it.

## Connect the Ethernet driver

After `esp_wifi_set_config(WIFI_IF_STA, ...)`, register one to eight
distinct wired client addresses. Pass a callback that queues a **copy**
of each incoming Ethernet frame for the wired transmit task.

```c
#include <string.h>
#include "cedarmac.h"

esp_err_t configure_bridge(const uint8_t clients[2][6],
                           void (*queue_copy)(void *, const uint8_t *, size_t),
                           void *queue)
{
    cedarmac_wds_config_t cfg = {
        .count = 2, .receive = queue_copy, .arg = queue,
    };
    memcpy(cfg.clients, clients, 2 * sizeof(cfg.clients[0]));
    return cedarmac_wds_configure(&cfg);
}
```

1. Start and connect the station as usual. The station's own IP stack
   remains active. Association and key exchange stay on the Wi-Fi side.
2. After `WIFI_EVENT_STA_CONNECTED`, call
   `cedarmac_wds_transmit(frame, length)` from the wired receive task.
   Supply the Ethernet header and payload without FCS, 14–1514 bytes.
   The call copies the frame. `ESP_OK` means queued. Handle
   `ESP_ERR_NO_MEM` as backpressure. Stop submitting on disconnect.
3. The receive callback runs on the radio task. Its frame expires when
   the callback returns. Avoid blocking, calling Wi-Fi APIs or retaining
   the pointer. Send the queued copy on Ethernet from another task.
4. Stop Wi-Fi before changing clients or calling
   `cedarmac_wds_configure(NULL)`. Stop preserves the configuration, so
   keep the callback context valid if restarting. A new station profile,
   restore or deinitialization clears the registration.

Only untagged Ethernet II is forwarded. Unicast for a registered wired
host goes only to the callback. Upstream broadcasts and multicast also
reach the station. Reflections, unregistered wired sources, EAPOL and
reserved bridge link-local destinations stay off the forwarding path.
The application and Ethernet switch handle local wired traffic. CedarMAC
does no address translation, client discovery or spanning tree.

## Two-board radio test

Build the [same test firmware](../tests/wds_pair.c) for two ESP32 boards.
Flashing replaces their applications. Close serial monitors and adjust
the port names for your computer.

```sh
idf.py -B build-wds -D SDKCONFIG="$PWD/sdkconfig.wds" \
    -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.api.defaults;tests/sdkconfig.wds.defaults" \
    -D CEDARMAC_IDF_APP="$PWD/tests/wds_pair.c" build
idf.py -B build-wds -p /dev/ttyUSB0 flash
idf.py -B build-wds -p /dev/ttyUSB1 flash
python3 tests/wds_pair.py --ap /dev/ttyUSB1 --station /dev/ttyUSB0
```

The [USB controller](../tests/wds_pair.py) supplies a random WPA2
profile in RAM. The AP has room for one associated station. The other
board runs the station plus two independent DHCP clients on local
Ethernet interfaces. IPv4 forwarding and NAT are disabled.

Each run checks three separate leases and five pings in each direction
on all three interfaces. The controller then reboots the station,
leaves the AP running and repeats the checks. The radio test covers
CedarMAC at both ends. A third-party AP may allow association but
discard four-address traffic before DHCP completes.

## Volunteer hardware check

1. Use an isolated LAN with DHCP and a compatible AP. Connect two wired
   clients to a switch behind the ESP32. Disable alternate uplinks on
   the clients. Register their Ethernet addresses locally.
2. Connect the station and check that the AP accepts four-address
   traffic. Verify radio acknowledgments and two simultaneous leases
   on the upstream subnet. Each lease should match its wired client.
3. Ping the upstream gateway from both clients, then disconnect and
   rejoin the station. Repeat after renewing the leases. Check that an
   unregistered client cannot use the bridge.
4. Report the board and Ethernet adapter models, AP software, security
   mode and which steps passed in [#7](https://github.com/nuclearcat/cedarmac/issues/7).
   Omit network names, addresses, credentials, logs and packet captures.
