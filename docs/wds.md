# Four-address Ethernet bridge

**Hardware verification pending.** The bridge lets wired clients keep
their own Ethernet addresses behind one Wi-Fi station. In the host test,
two lwIP clients obtained separate upstream DHCP leases in memory.
The next step is to [test the ESP32 radio, Ethernet interface and AP together](#volunteer-hardware-check).
We track that work in [CedarMAC #7](https://github.com/nuclearcat/cedarmac/issues/7).

## What you need

- A [CedarMAC API build](api.md#build-your-own-application) with
  `CONFIG_CEDARMAC_WDS=y`. Select `WIFI_MODE_STA`. This option defaults
  to off. The station uses ordinary Wi-Fi until configured below.
- An upstream AP supporting [Linux four-address stations](https://wireless.docs.kernel.org/en/latest/en/users/documentation/iw.html#using-4-address-for-ap-and-client-mode).
  For hostapd, enable `wds_sta=1` and attach the per-station interface
  to the LAN bridge. Check that the AP driver supports this mode.
  A vendor's “WDS” setting alone does not establish compatibility.
  Use WPA2 or WPA3 Personal with CCMP for pairwise and group traffic.
  Open networks are supported for isolated lab tests.
- An Ethernet adapter that can pass frames addressed to other hosts on
  the upstream LAN. The application owns the Ethernet driver. Use one
  physical path between the two segments to prevent a forwarding loop.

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

## Volunteer hardware check

1. Use an isolated LAN with DHCP and a compatible AP. Connect two wired
   clients to a switch behind the ESP32. Disable alternate uplinks on
   the clients. Register their Ethernet addresses locally.
2. Connect the station and check that the AP creates its four-address
   interface. Verify radio acknowledgments and two simultaneous leases
   on the upstream subnet. Each lease should match its wired client.
3. Ping the upstream gateway from both clients, then disconnect and
   rejoin the station. Repeat after renewing the leases. Check that an
   unregistered client cannot use the bridge.
4. Report the board and Ethernet adapter models, AP software, security
   mode and which steps passed in [#7](https://github.com/nuclearcat/cedarmac/issues/7).
   Omit network names, addresses, credentials, logs and packet captures.
