// SPDX-License-Identifier: MIT
#include "net_port.h"
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
#include "cedarmac.h"
#endif
#include "station.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>

// Senders run on other tasks. The radio task releases each share.
static portMUX_TYPE backlog_guard = portMUX_INITIALIZER_UNLOCKED;

static bool admit(net_port_t *port, const uint8_t *dest)
{
    if (!port->backlog) {
        return true;
    }
    portENTER_CRITICAL(&backlog_guard);
    bool room = ap_backlog_admit(port->backlog, dest);
    portEXIT_CRITICAL(&backlog_guard);
    return room;
}

static void release(net_port_t *port, const uint8_t *dest)
{
    if (port->backlog) {
        portENTER_CRITICAL(&backlog_guard);
        ap_backlog_release(port->backlog, dest);
        portEXIT_CRITICAL(&backlog_guard);
    }
}

static bool submit_packet(net_port_t *port, net_packet_t *packet, TickType_t wait)
{
#ifdef CONFIG_CEDARMAC_STA_WMM
    if (port->slots) {
        if (xSemaphoreTake(port->slots, wait) != pdPASS) {
            return false;
        }
        // A reserved slot always has room in the submission queue.
        if (xQueueSendToBack(port->queue, &packet, 0) != pdPASS) {
            xSemaphoreGive(port->slots);
            return false;
        }
        return true;
    }
#endif
    return xQueueSendToBack(port->queue, &packet, wait) == pdPASS;
}

static bool enqueue(net_port_t *port, net_packet_t *packet)
{
    if (submit_packet(port, packet, 0)) {
        return true;
    }
    // Only another task can wait for the radio to free a slot.
    if (!port->max_wait || port->worker == xTaskGetCurrentTaskHandle()) {
        return false;
    }
    atomic_fetch_add_explicit(&port->waits, 1, memory_order_relaxed);
    int64_t started = esp_timer_get_time();
    bool queued = submit_packet(port, packet, port->max_wait);
    unsigned elapsed = esp_timer_get_time() - started;
    unsigned peak = atomic_load_explicit(&port->wait_peak_us, memory_order_relaxed);
    while (elapsed > peak && !atomic_compare_exchange_weak_explicit(&port->wait_peak_us,
            &peak, elapsed, memory_order_relaxed, memory_order_relaxed)) {
    }
    if (!queued) {
        atomic_fetch_add_explicit(&port->wait_timeouts, 1, memory_order_relaxed);
    }
    return queued;
}

esp_err_t net_port_send(net_port_t *port, const void *data, size_t length)
{
    if (!data || length < 14 || length > STA_MAX_ETHERNET) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!port->worker) {
        return ESP_ERR_INVALID_STATE;
    }

    if (!admit(port, data)) {
        atomic_fetch_add_explicit(&port->drops, 1, memory_order_relaxed);
        return ESP_ERR_NO_MEM;
    }
    // wlanif may free or reuse the pbuf immediately after this call.
    net_packet_t *packet = malloc(sizeof(*packet) + length);
    if (packet) {
        packet->length = length;
        memcpy(packet->bytes, data, length);
        if (enqueue(port, packet)) {
            xTaskNotify(port->worker, 0, eNoAction);
            return ESP_OK;
        }
        free(packet);
    } else {
        atomic_fetch_add_explicit(&port->no_memory, 1, memory_order_relaxed);
    }
    release(port, data);
    atomic_fetch_add_explicit(&port->drops, 1, memory_order_relaxed);
    return ESP_ERR_NO_MEM;
}

static esp_err_t send_raw(void *driver, void *data, size_t length)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    return net_port_send(((struct wifi_netif_driver *)driver)->port, data, length);
#else
    return net_port_send(driver, data, length);
#endif
}

static esp_err_t send_frame(void *driver, void *data, size_t length, void *pbuf)
{
    (void)pbuf;
    return send_raw(driver, data, length);
}

static void release_input(void *driver, void *allocation)
{
    (void)driver;
    free(allocation);
}

bool net_port_input(net_port_t *port, uint8_t *buffer, size_t length)
{
    // wlanif_input returns the final argument to release_input even if the
    // interface is down, the pbuf allocation fails or lwIP rejects the frame.
    esp_netif_receive_t receive = esp_netif_receive;
#ifdef CONFIG_CEDARMAC_IDF_API
    receive = atomic_load(&port->receive);
    if (!receive) {
        // A low-level driver has been attached without an RX callback.
        free(buffer);
        return false;
    }
#endif
    esp_err_t err = receive(port->iface, buffer, length, buffer);
    if (err == ESP_ERR_NO_MEM) {
        atomic_fetch_add_explicit(&port->input_no_memory, 1, memory_order_relaxed);
    }
    return err == ESP_OK;
}

net_packet_t *net_port_take_data(net_port_t *port, const wmm_edca_t *edca, int tid)
{
    net_packet_t *packet;
#ifdef CONFIG_CEDARMAC_STA_WMM
    if (port->slots) {
        while (xQueueReceive(port->queue, &packet, 0) == pdPASS) {
            traffic_put(&port->traffic, packet, edca);
        }
        packet = traffic_take(&port->traffic, edca, tid);
        if (packet) {
            xSemaphoreGive(port->slots);
        }
        return packet;
    }
#endif
    return xQueueReceive(port->queue, &packet, 0) == pdPASS ? packet : NULL;
}

#ifdef CONFIG_CEDARMAC_TX_AMSDU
void net_port_consume_staged(net_port_t *port)
{
    net_packet_t *p = traffic_take(&port->traffic, NULL, -1);
    configASSERT(p);
    free(p);
    xSemaphoreGive(port->slots);
}
#endif

static void collect(net_port_t *port)
{
    // Admission bounds the queued and held frames together.
    ap_backlog_t *b = port->backlog;
    while (b->count < AP_BACKLOG_TOTAL && xQueueReceive(port->queue, &b->held[b->count], 0) == pdPASS) {
        ++b->count;
    }
}

void net_port_offer(net_port_t *port, ap_offer_fn offer, void *ctx)
{
    net_packet_t *done[AP_BACKLOG_TOTAL];
    collect(port);
    unsigned n = ap_backlog_offer(port->backlog, offer, ctx, done);
    for (unsigned i = 0; i < n; ++i) {
        release(port, done[i]->bytes);
        free(done[i]);
    }
}

net_packet_t *net_port_take(net_port_t *port)
{
    ap_backlog_t *b = port->backlog;
    if (!b) {
        return net_port_take_data(port, NULL, -1);
    }
    collect(port);
    if (!b->count) {
        return NULL;
    }
    net_packet_t *packet = b->held[0];
    memmove(b->held, b->held + 1, --b->count * sizeof(b->held[0]));
    release(port, packet->bytes);
    return packet;
}

void net_port_flush(net_port_t *port)
{
    net_packet_t *packet;
    while ((packet = net_port_take(port))) {
        free(packet);
    }
}

unsigned net_port_depth(const net_port_t *port)
{
    unsigned depth = uxQueueMessagesWaiting(port->queue);
    if (port->backlog) {
        depth += port->backlog->count;
    }
#ifdef CONFIG_CEDARMAC_STA_WMM
    depth += port->traffic.count;
#endif
    return depth;
}

bool net_port_pending(const net_port_t *port)
{
    return net_port_depth(port) != 0;
}

void net_port_close(net_port_t *port)
{
    if (port->iface) {
        esp_netif_destroy(port->iface);
        port->iface = NULL;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    if (port->driver) {
        port->driver->base.netif = NULL;
        port->driver = NULL;
        atomic_store(&port->receive, NULL);
    }
#endif
    if (port->queue) {
        net_port_flush(port);
        vQueueDelete(port->queue);
        port->queue = NULL;
    }
    free(port->backlog);
    port->backlog = NULL;
#ifdef CONFIG_CEDARMAC_STA_WMM
    if (port->slots) {
        vSemaphoreDelete(port->slots);
        port->slots = NULL;
    }
#endif
}

esp_err_t net_port_detach(net_port_t *port)
{
    // Remove callbacks before freeing their queues. The application
    // retains the interface and may attach it again or destroy it.
    const esp_netif_driver_ifconfig_t empty = {0};
    esp_err_t err = esp_netif_set_driver_config(port->iface, &empty);
    if (err == ESP_OK) {
        port->iface = NULL;
        net_port_close(port);
    }
    return err;
}

static esp_err_t bind_driver(esp_netif_t *iface, void *handle)
{
    const esp_netif_driver_ifconfig_t ops = {
        .handle = handle,
        .driver_free_rx_buffer = release_input,
        .transmit_wrap = send_frame,
        .transmit = send_raw,
    };
    return esp_netif_set_driver_config(iface, &ops);
}

#ifdef CONFIG_CEDARMAC_IDF_API
// ESP-NETIF assigns the new handle before calling post_attach and leaves
// it in place on failure. Restore any existing CedarMAC binding.
void net_port_restore_driver(esp_netif_t *iface, net_port_t *port)
{
    if (port) {
        bind_driver(iface, port->driver);
    } else {
        const esp_netif_driver_ifconfig_t empty = {0};
        esp_netif_set_driver_config(iface, &empty);
    }
}
#endif

esp_err_t net_port_attach(net_port_t *port, net_role_t role, esp_netif_t *iface,
                          struct wifi_netif_driver *driver)
{
    if (!port || !iface || (role != NET_PORT_STA && role != NET_PORT_AP)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (port->iface || port->queue || esp_netif_get_io_driver(iface) != driver ||
        esp_netif_is_netif_up(iface)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_netif_flags_t flags = esp_netif_get_flags(iface);
    if (flags & (role == NET_PORT_STA ? ESP_NETIF_DHCP_SERVER : ESP_NETIF_DHCP_CLIENT)) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned depth = role == NET_PORT_STA ? NET_PORT_STA_DEPTH : NET_PORT_AP_DEPTH;
    port->queue = xQueueCreate(depth, sizeof(net_packet_t *));
    if (!port->queue) {
        return ESP_ERR_NO_MEM;
    }
    if (role == NET_PORT_AP) {
        port->backlog = calloc(1, sizeof(*port->backlog));
        if (!port->backlog) {
            net_port_close(port);
            return ESP_ERR_NO_MEM;
        }
    }
#ifdef CONFIG_CEDARMAC_STA_WMM
    if (role == NET_PORT_STA) {
        port->slots = xSemaphoreCreateCounting(depth, depth);
        if (!port->slots) {
            net_port_close(port);
            return ESP_ERR_NO_MEM;
        }
    }
#endif
    port->max_wait = role == NET_PORT_STA ? pdMS_TO_TICKS(NET_PORT_STA_WAIT_MS) : 0;
#ifdef CONFIG_CEDARMAC_IDF_API
    port->local = (struct wifi_netif_driver){.port = port, .role = role};
    port->driver = driver ? driver : &port->local;
    port->driver->base.netif = iface;
    atomic_store(&port->receive, driver ? NULL : esp_netif_receive);
#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
    atomic_store(&port->nd6_registered, false);
#endif
    esp_err_t err = bind_driver(iface, port->driver);
#else
    esp_err_t err = bind_driver(iface, port);
#endif
    if (err != ESP_OK) {
        net_port_close(port);
        return err;
    }
    port->iface = iface;
    return ESP_OK;
}

static esp_err_t create_netif(net_port_t *port, net_role_t role, const uint8_t mac[6],
                              esp_netif_inherent_config_t *settings, const esp_netif_netstack_config_t *stack)
{
    memcpy(settings->mac, mac, sizeof(settings->mac));
    const esp_netif_config_t config = {.base = settings, .stack = stack};
    esp_netif_t *iface = esp_netif_new(&config);
    if (!iface) {
        return ESP_ERR_NO_MEM;
    }
    // Fill lwIP's hwaddr before DHCP. Externally created interfaces keep
    // their initial MAC until open_port() selects the radio address.
    esp_err_t err = esp_netif_set_mac(iface, settings->mac);
    if (err == ESP_OK) {
        err = net_port_attach(port, role, iface, NULL);
    }
    if (err != ESP_OK) {
        esp_netif_destroy(iface);
        return err;
    }
    if (role == NET_PORT_STA) {
        err = esp_netif_set_hostname(port->iface, settings->if_desc);
    }
    if (err != ESP_OK) {
        net_port_close(port);
    }
    return err;
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t net_port_open_virtual(net_port_t *port, const uint8_t mac[6], esp_netif_t *primary,
                                esp_netif_ip_info_t *primary_ip, esp_netif_ip_info_t *second_ip)
{
    esp_err_t err = esp_netif_get_ip_info(primary, primary_ip);
    if (err != ESP_OK) {
        return err;
    }
    *second_ip = (esp_netif_ip_info_t){
        .ip.addr = ESP_IP4TOADDR(192, 168, 5, 1),
        .gw.addr = ESP_IP4TOADDR(192, 168, 5, 1),
        .netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0),
    };
    uint32_t common = primary_ip->netmask.addr & second_ip->netmask.addr;
    if (!primary_ip->ip.addr || !((primary_ip->ip.addr ^ second_ip->ip.addr) & common)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_netif_inherent_config_t settings = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    settings.if_key = CEDARMAC_VIRTUAL_AP_IFKEY;
    settings.if_desc = "cedarmac-ap2";
    settings.ip_info = second_ip;
    settings.route_prio = 0;
    return create_netif(port, NET_PORT_AP, mac, &settings, ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP);
}
#endif

esp_err_t net_port_open(net_port_t *port, net_role_t role, const uint8_t mac[6])
{
    if (!port || !mac || (role != NET_PORT_STA && role != NET_PORT_AP)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (port->iface || port->queue) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_netif_inherent_config_t settings = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    const esp_netif_netstack_config_t *stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA;
    settings.if_desc = "cedarmac";
    if (role == NET_PORT_AP) {
#ifdef CONFIG_ESP_WIFI_SOFTAP_SUPPORT
        settings = (esp_netif_inherent_config_t)ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
        settings.if_desc = "cedarmac-ap";
        stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP;
#else
        return ESP_ERR_NOT_SUPPORTED;
#endif
    }
    return create_netif(port, role, mac, &settings, stack);
}
