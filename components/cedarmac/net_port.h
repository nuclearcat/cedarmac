// SPDX-License-Identifier: MIT
#pragma once

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_netif.h"
#include "traffic.h"
#include "ap_backlog.h"
#include "freertos/semphr.h"

// Hold two default receive windows of replies. A larger RX agreement
// must not increase the memory available to an unrelated TX backlog.
// A sleeping peer can receive a whole train of requests at wake.
// Make room for replies while the radio is retrying the previous
// transmission. Only the submitting task can wait for the radio.
enum { NET_PORT_STA_DEPTH = 16, NET_PORT_STA_WAIT_MS = 150, NET_PORT_AP_DEPTH = AP_BACKLOG_TOTAL };

typedef enum { NET_PORT_STA, NET_PORT_AP } net_role_t;
typedef struct net_port net_port_t;
struct wifi_netif_driver;

#ifdef CONFIG_CEDARMAC_IDF_API
// esp_netif_attach() expects the driver base at offset zero.
struct wifi_netif_driver {
    esp_netif_driver_base_t base;
    net_port_t *port;
    net_role_t role;
};
#endif

// Each role owns one zero-initialized port. Publish its task handle before
// starting the netif.
struct net_port {
    esp_netif_t *iface;
    TaskHandle_t worker;
    QueueHandle_t queue;
    ap_backlog_t *backlog;  // SoftAP ports only.
#ifdef CONFIG_CEDARMAC_STA_WMM
    SemaphoreHandle_t slots;
    traffic_t traffic;
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    bool manual;  // A custom interface without default event handling.
#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
    atomic_bool nd6_registered;
#endif
    struct wifi_netif_driver local;  // Built-in handles never require a heap allocation.
    struct wifi_netif_driver *driver;
    _Atomic(esp_netif_receive_t) receive;
#endif
    TickType_t max_wait;
    atomic_uint drops, waits;
    atomic_uint wait_peak_us, wait_timeouts, no_memory, input_no_memory;
};

#ifdef CONFIG_CEDARMAC_IDF_API
// The default netifs can be created by the application before Wi-Fi
// initialization and kept across stop/start. Implicit netifs are owned
// by the driver for the duration of one start.
net_port_t *idf_sta_port(void);
net_port_t *idf_ap_port(void);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
net_port_t *idf_virtual_port(void);
#endif
esp_err_t idf_open_port(net_role_t role);
void idf_release_port(net_role_t role);
void net_port_restore_driver(esp_netif_t *iface, net_port_t *port);
#endif
static inline void net_port_action(net_port_t *port, esp_event_handler_t action)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    if (port->manual) {
        return;
    }
#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
    // Stock registers the default AP callback on start and the station
    // callback on connect. It retains the mapping until driver teardown.
    if (port->driver == &port->local &&
        action == (port->driver->role == NET_PORT_AP ? esp_netif_action_start : esp_netif_action_connected)) {
        atomic_store(&port->nd6_registered, true);
    }
#endif
#endif
    action(port->iface, NULL, 0, NULL);
}

void net_port_close(net_port_t *port);
esp_err_t net_port_detach(net_port_t *port);
esp_err_t net_port_attach(net_port_t *port, net_role_t role, esp_netif_t *iface,
                          struct wifi_netif_driver *driver);
esp_err_t net_port_open(net_port_t *port, net_role_t role, const uint8_t mac[6]);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t net_port_open_virtual(net_port_t *port, const uint8_t mac[6], esp_netif_t *primary,
                                esp_netif_ip_info_t *primary_ip, esp_netif_ip_info_t *second_ip);
#endif
// The caller frees the returned packet after consuming its contents.
net_packet_t *net_port_take(net_port_t *port);
net_packet_t *net_port_take_data(net_port_t *port, const wmm_edca_t *edca, int tid);
unsigned net_port_depth(const net_port_t *port);
#ifdef CONFIG_CEDARMAC_TX_AMSDU
// Consume only the packet returned by traffic_peek, leaving any
// concurrent ESP-NETIF submissions in the handoff queue.
void net_port_consume_staged(net_port_t *port);
#endif
// SoftAP ports. Offer every waiting frame to the radio. A frame that must
// wait stays here and holds back only its own destination.
void net_port_offer(net_port_t *port, ap_offer_fn offer, void *ctx);
// Queue a copy. Never waits for a free slot when called by the radio task.
esp_err_t net_port_send(net_port_t *port, const void *data, size_t length);
bool net_port_pending(const net_port_t *port);
void net_port_flush(net_port_t *port);
// Transfers ownership of the heap buffer to the RX callback, including on failure.
bool net_port_input(net_port_t *port, uint8_t *buffer, size_t length);
