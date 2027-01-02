// SPDX-License-Identifier: MIT
// One downstream WPA2 client, two DHCP leases, one upstream Wi-Fi association.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_net_stack.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/netif.h"
#include "lwip/tcpip.h"
#include "profile.h"
#include "relay.h"
#ifdef RELAY_MANAGED
#include "admin.h"
#include "update.h"
#endif
#ifdef CONFIG_RELAY_STICKC_QUIET
#include "../../../main/m5stickc.h"
#endif

#if defined(CONFIG_LWIP_IP_FORWARD) || defined(CONFIG_LWIP_IPV4_NAPT) ||                           \
    defined(CONFIG_CEDARMAC_STA_ONLY)
#error "This example uses APSTA with lwIP routing and NAT disabled"
#endif

enum { UP = BIT0, LOST = BIT1, STOPPED = BIT2 };
static EventGroupHandle_t events;
static esp_netif_t *station, *ap;
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static relay_link_t link_info;
static relay_lease_t lease;
static unsigned generation;
#ifdef RELAY_MANAGED
static relay_counters_t traffic;
static int64_t connected_at;
#endif

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

// The event loop owns link changes. The radio task processes frames in order.
// A queued transmission belongs to just one association on each side.
static void clear_binding(void)
{
    lease = (relay_lease_t){0};
    ++generation;
}

#ifdef RELAY_MANAGED
void relay_snapshot(relay_snapshot_t *out)
{
    int64_t now = now_ms();
    portENTER_CRITICAL(&guard);
    relay_link_t link = link_info;
    relay_lease_t active = lease;
    int64_t since = connected_at;
    out->traffic = traffic;
    portEXIT_CRITICAL(&guard);
    out->local = link.local;
    out->mask = link.mask;
    out->gateway = link.gateway;
    out->port = link.discovery_port;
    out->connected_seconds = link.local && now >= since ? (now - since) / 1000 : 0;
    out->joined = memcmp(link.client, (uint8_t[6]){0}, 6) != 0;
    out->client = relay_bound(&active, now) ? active.address : 0;
    out->lease_seconds = out->client ? (active.expires - now) / 1000 : 0;
    out->confirmed = out->client && active.confirmed;
}

void relay_reset_counters(void)
{
    portENTER_CRITICAL(&guard);
    traffic = (relay_counters_t){0};
    portEXIT_CRITICAL(&guard);
}

void relay_set_discovery(uint16_t port)
{
    portENTER_CRITICAL(&guard);
    link_info.discovery_port = port;
    portEXIT_CRITICAL(&guard);
}

void relay_reconnect(void)
{
    xEventGroupSetBits(events, LOST);
}

static void record_tx(bool upstream, size_t bytes, bool ok)
{
    portENTER_CRITICAL(&guard);
    if (!ok) {
        ++traffic.errors;
    } else if (upstream) {
        ++traffic.up_packets;
        traffic.up_bytes += bytes;
    } else {
        ++traffic.down_packets;
        traffic.down_bytes += bytes;
    }
    portEXIT_CRITICAL(&guard);
}
#endif

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        uint32_t local = ntohl(e->ip_info.ip.addr);
        uint32_t gateway = ntohl(e->ip_info.gw.addr);
        uint32_t mask = ntohl(e->ip_info.netmask.addr);
        portENTER_CRITICAL(&guard);
        if (local != link_info.local || gateway != link_info.gateway || mask != link_info.mask) {
            clear_binding();
#ifdef RELAY_MANAGED
            connected_at = now_ms();
#endif
            link_info.local = local;
            link_info.gateway = gateway;
            link_info.mask = mask;
        }
        portEXIT_CRITICAL(&guard);
        printf("Relay IP " IPSTR "\n", IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(events, UP);
    } else if ((base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) ||
               (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)) {
        portENTER_CRITICAL(&guard);
#ifdef RELAY_MANAGED
        if (link_info.local) {
            ++traffic.disconnects;
        }
#endif
        link_info.local = 0;
        clear_binding();
        portEXIT_CRITICAL(&guard);
        xEventGroupSetBits(events, LOST);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_STOP) {
        xEventGroupSetBits(events, STOPPED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STACONNECTED) {
        const wifi_event_ap_staconnected_t *e = data;
        portENTER_CRITICAL(&guard);
        clear_binding();
        memcpy(link_info.client, e->mac, 6);
#ifdef RELAY_MANAGED
        ++traffic.joins;
#endif
        portEXIT_CRITICAL(&guard);
    } else if (base == WIFI_EVENT &&
               (id == WIFI_EVENT_AP_STADISCONNECTED || id == WIFI_EVENT_AP_STOP)) {
        portENTER_CRITICAL(&guard);
        memset(link_info.client, 0, 6);
        clear_binding();
        portEXIT_CRITICAL(&guard);
    }
}

typedef struct {
    unsigned generation;
    int64_t deadline;
    struct pbuf *ip;
    ip4_addr_t destination;
} outgoing_t;

// Send the original IPv4 datagram through the station's ARP table. lwIP
// chooses a LAN neighbor or the gateway and queues during ARP resolution.
// Its output function must run on the TCP/IP thread, never on the radio task.
static void send_ip(void *arg)
{
    outgoing_t *out = arg;
    struct netif *net = esp_netif_get_netif_impl(station);
    portENTER_CRITICAL(&guard);
    bool current = out->generation == generation;
    portEXIT_CRITICAL(&guard);
    if (current && now_ms() < out->deadline && net && netif_is_up(net) && netif_is_link_up(net)) {
#ifdef RELAY_MANAGED
        size_t size = out->ip->tot_len + 14;
        record_tx(true, size, net->output(net, out->ip, &out->destination) == ERR_OK);
#else
        net->output(net, out->ip, &out->destination);
#endif
    }
    pbuf_free(out->ip);
    free(out);
}

static esp_err_t queue_ip(const uint8_t *ip, unsigned epoch, int64_t deadline)
{
    unsigned len = ((unsigned)ip[2] << 8) | ip[3];
    outgoing_t *out = malloc(sizeof(*out));
    if (!out) {
        return ESP_ERR_NO_MEM;
    }
    out->generation = epoch;
    out->deadline = deadline;
    memcpy(&out->destination.addr, ip + 16, 4);
    out->ip = pbuf_alloc(PBUF_LINK, len, PBUF_RAM);
    if (out->ip) {
        if (pbuf_take(out->ip, ip, len) == ERR_OK && tcpip_try_callback(send_ip, out) == ERR_OK) {
            return ESP_OK;
        }
        pbuf_free(out->ip);
    }
    free(out);
    return ESP_ERR_NO_MEM;
}

// CedarMAC supplies writable Ethernet II frames. esp_netif_transmit copies
// them before returning. Pass each original to lwIP or release it exactly once.
static esp_err_t receive(esp_netif_t *net, void *data, size_t len, void *allocation)
{
    uint8_t *eth = data;
    uint8_t original[12];
    if (len < 14) {
        esp_netif_free_rx_buffer(net, allocation);
        return ESP_OK;
    }
    memcpy(original, eth, sizeof(original));
    portENTER_CRITICAL(&guard);
    relay_link_t link = link_info;
    relay_lease_t state = lease;
    unsigned epoch = generation;
    portEXIT_CRITICAL(&guard);

    // A DHCP release uses the old deadline even as it clears the binding.
    int64_t deadline = state.expires;
    relay_action_t action = relay_frame(&link, &state, net == ap, eth, len, now_ms());
    if (action == RELAY_LOCAL) {
        return esp_netif_receive(net, data, len, allocation);
    }

    portENTER_CRITICAL(&guard);
    if (generation == epoch) {
#ifdef RELAY_MANAGED
        if (state.address && lease.pending && !state.pending) {
            ++traffic.leases;
        }
        if (action == RELAY_PROXY) {
            ++traffic.proxy;
        } else if (action == RELAY_BROADCAST || action == RELAY_DISCOVERY_TO_LAN) {
            ++traffic.broadcasts;
        } else if (action == RELAY_DROP) {
            ++traffic.filtered;
        }
#endif
        if (lease.address != state.address) {
            epoch = ++generation;
        }
        lease = state;
    } else {
        action = RELAY_DROP;
    }
    portEXIT_CRITICAL(&guard);

    esp_err_t err = ESP_OK;
    switch (action) {
    case RELAY_TO_AP:
        err = esp_netif_transmit(ap, eth, len);
        break;
    case RELAY_TO_LAN:
    case RELAY_DISCOVERY_TO_LAN:
        err = esp_netif_transmit(station, eth, len);
        break;
    case RELAY_PROXY:
        err = esp_netif_transmit(station, eth, 42);
        break;
    case RELAY_TO_IP:
        err = queue_ip(eth + 14, epoch, deadline);
        break;
    case RELAY_BROADCAST:
        err = esp_netif_transmit(ap, eth, len);
#ifdef RELAY_MANAGED
        record_tx(false, len, err == ESP_OK);
#endif
        memcpy(eth, original, sizeof(original));
        return esp_netif_receive(net, data, len, allocation);
    default:
        break;
    }
#ifdef RELAY_MANAGED
    if (action != RELAY_DROP && (action != RELAY_TO_IP || err != ESP_OK)) {
        record_tx(net == ap || action == RELAY_PROXY, action == RELAY_PROXY ? 42 : len, err == ESP_OK);
    }
#endif
    esp_netif_free_rx_buffer(net, allocation);
    return err;
}

static void configure(void)
{
    wifi_config_t client = {0}, server = {0};
    relay_profile(&client, &server, &link_info.discovery_port);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    station = esp_netif_create_default_wifi_sta();
    ap = esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(station && ap ? ESP_OK : ESP_ERR_NO_MEM);
    // Only the upstream router assigns addresses. Do not run a second server.
    ESP_ERROR_CHECK(esp_netif_dhcps_stop(ap));
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &client));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &server));
    explicit_bzero(&client, sizeof(client));
    explicit_bzero(&server, sizeof(server));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, link_info.station));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_AP, link_info.ap));
    ESP_ERROR_CHECK(esp_wifi_register_if_rxcb(esp_netif_get_io_driver(station), receive, station));
    ESP_ERROR_CHECK(esp_wifi_register_if_rxcb(esp_netif_get_io_driver(ap), receive, ap));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
}

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef RELAY_MANAGED
    update_boot();
#endif
#ifdef CONFIG_RELAY_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    events = xEventGroupCreate();
    ESP_ERROR_CHECK(events ? ESP_OK : ESP_ERR_NO_MEM);
    configure();
#ifdef RELAY_MANAGED
    admin_start(station);
#endif
    unsigned backoff = 1;
    for (;;) {
        xEventGroupClearBits(events, UP | LOST | STOPPED);
        ESP_ERROR_CHECK(esp_wifi_start());
        ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
        esp_err_t err = esp_wifi_connect();
        EventBits_t bits = err == ESP_OK ? xEventGroupWaitBits(events, UP | LOST, pdFALSE, pdFALSE,
                                                               pdMS_TO_TICKS(30000))
                                         : LOST;
        if ((bits & (UP | LOST)) == UP) {
            backoff = 1;
            uint32_t last = 0;
            while (
                !(xEventGroupWaitBits(events, LOST, pdFALSE, pdFALSE, pdMS_TO_TICKS(500)) & LOST)) {
                portENTER_CRITICAL(&guard);
                relay_lease_t active = lease;
                portEXIT_CRITICAL(&guard);
                uint32_t addr = relay_bound(&active, now_ms()) ? active.address : 0;
                if (addr && addr != last) {
                    esp_ip4_addr_t address = {.addr = htonl(addr)};
                    printf("Client IP " IPSTR "\n", IP2STR(&address));
                }
                last = addr;
            }
        }
        // Rejoin both sides after uplink loss. A downstream rejoin causes
        // a fresh DHCP exchange even if the router or subnet changed.
        ESP_ERROR_CHECK(esp_wifi_stop());
        xEventGroupWaitBits(events, STOPPED, pdTRUE, pdFALSE, portMAX_DELAY);
        printf("Retrying uplink in %u s\n", backoff);
        vTaskDelay(pdMS_TO_TICKS(1000 * backoff));
        if (backoff < 16) {
            backoff *= 2;
        }
    }
}
