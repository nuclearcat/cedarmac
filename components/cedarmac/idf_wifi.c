// SPDX-License-Identifier: MIT
// The ESP-IDF entry points submit synchronous commands. Exactly one
// radio task owns the driver state, PHY, key table and network roles.
#include "idf_driver.h"
#include "wifi_rate.h"
#include "cedarmac.h"
#include "esp_event.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "esp_wifi_default.h"
#include "esp_wifi_netif.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_rrm.h"
#ifdef CONFIG_CEDARMAC_SMARTCONFIG
#include "smartconfig.h"
#include "smartconfig_ack.h"
#include "esptouch_ack.h"
#endif
#ifdef CONFIG_CEDARMAC_MBO
#include "esp_mbo.h"
#endif
#include "esp_wnm.h"
#include "esp_timer.h"
#ifdef CONFIG_CEDARMAC_IBSS
#include "esp_random.h"
#endif
#include "net_port.h"
#ifdef CONFIG_CEDARMAC_RX_INFO
#include "rx_services.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

ESP_EVENT_DEFINE_BASE(WIFI_EVENT);

static _Atomic(SemaphoreHandle_t) gate;
static SemaphoreHandle_t done;
static StaticSemaphore_t done_storage;
static _Atomic(TaskHandle_t) worker;
static _Atomic(idf_command_t *) request;
static enum { PORT_IMPLICIT, PORT_DEFAULT, PORT_CUSTOM } ownership[2];
static bool default_handlers;
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
static esp_event_handler_instance_t power_reports;
#endif

typedef struct {
    SemaphoreHandle_t signal;
    esp_err_t result;
} scan_waiter_t;

void idf_event(wifi_event_t id, const void *event, size_t n)
{
    if (!idf_event_enabled(id)) {
        return;
    }
    // A handler on the default loop can itself be waiting for a Wi-Fi
    // command. Never wait for the queue to drain from the radio task.
    esp_err_t err = esp_event_post(WIFI_EVENT, id, event, n, 0);
    if (err != ESP_OK) {
        ESP_LOGW("cedarmac", "Wi-Fi event %u unavailable (%d)", (unsigned)id, err);
    }
}

void idf_scan_signal(void *waiter, esp_err_t result)
{
    scan_waiter_t *w = waiter;
    w->result = result;
    xSemaphoreGive(w->signal);
}

int64_t idf_clock_us(void)
{
    return esp_timer_get_time();
}

esp_err_t idf_read_mac(wifi_interface_t role, uint8_t mac[6])
{
    return esp_read_mac(mac, role == WIFI_IF_STA ? ESP_MAC_WIFI_STA : ESP_MAC_WIFI_SOFTAP);
}

static void radio_task(void *arg)
{
    for (;;) {
        idf_command_t *cmd = atomic_exchange(&request, NULL);
        if (cmd) {
            cmd->result = idf_dispatch(cmd);
#ifdef CONFIG_CEDARMAC_RX_INFO
            // Filters and callbacks belong to the initialized driver. Only
            // the hardware settings depend on the lifetime of the radio.
            if (cmd->result == ESP_OK) {
                if (cmd->op == IDF_INIT) {
                    rx_services_init(NULL);
                } else if (cmd->op == IDF_DEINIT) {
                    rx_services_deinit();
                }
            }
#endif
            bool quit = (cmd->op == IDF_DEINIT && cmd->result == ESP_OK) ||
                        (cmd->op == IDF_INIT && cmd->result != ESP_OK);
            if (quit) {
                atomic_store(&worker, NULL);
            }
            // No access to caller-owned memory after the signal.
            xSemaphoreGive(done);
            if (quit) {
                // The requester retires this task after its final notify.
                // It can run on the other core and still hold our handle.
                vTaskSuspend(NULL);
                return;
            }
        }
        if (idf.started) {
            idf_radio_step();
#ifdef CONFIG_CEDARMAC_STA_RECORDER
            idf_recorder_poll();
#endif
        } else {
            uint32_t ignored;
            xTaskNotifyWait(0, UINT32_MAX, &ignored, portMAX_DELAY);
        }
    }
}

static SemaphoreHandle_t api_mutex(void)
{
    SemaphoreHandle_t m = atomic_load(&gate);
    if (!m) {
        SemaphoreHandle_t next = xSemaphoreCreateMutex();
        if (!next) {
            return NULL;
        }
        if (!atomic_compare_exchange_strong(&gate, &m, next)) {
            vSemaphoreDelete(next);
        } else {
            m = next;
        }
    }
    return m;
}

static esp_err_t submit(idf_command_t cmd)
{
    // A callback on the radio task cannot synchronously wait for itself.
    if (atomic_load(&worker) == xTaskGetCurrentTaskHandle()) {
        return ESP_ERR_WIFI_WOULD_BLOCK;
    }
    SemaphoreHandle_t m = api_mutex();
    if (!m) {
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    // Default-loop handlers can call back into the Wi-Fi API. Never
    // acquire the event-loop lock with the API mutex held. Only the
    // owner of a successful init retains its handler instance.
    esp_event_handler_instance_t handler = cmd.op == IDF_INIT ? idf_power_reports_subscribe() : NULL;
#endif
    xSemaphoreTake(m, portMAX_DELAY);
    TaskHandle_t task = atomic_load(&worker);
    esp_err_t result = ESP_OK;
    if (cmd.op == IDF_INIT) {
        if (task) {
            result = ESP_ERR_INVALID_STATE;
        } else {
            done = xSemaphoreCreateBinaryStatic(&done_storage);
            const wifi_init_config_t *c = cmd.input;
            if (xTaskCreatePinnedToCore(radio_task, "cedarmac", c->wifi_task_stack_size,
                                        NULL, 22, &task, 0) != pdPASS) {
                result = ESP_ERR_NO_MEM;
            } else {
                atomic_store(&worker, task);
            }
        }
    } else if (!task) {
        result = ESP_ERR_WIFI_NOT_INIT;
    }
    if (result == ESP_OK) {
        atomic_store(&request, &cmd);
        xTaskNotify(task, 0, eNoAction);
        xSemaphoreTake(done, portMAX_DELAY);
        result = cmd.result;
        if (!atomic_load(&worker)) {
            vTaskDelete(task);
        }
    }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (result == ESP_OK && cmd.op == IDF_INIT) {
        power_reports = handler;
        handler = NULL;
    } else if (result == ESP_OK && cmd.op == IDF_DEINIT) {
        handler = power_reports;
        power_reports = NULL;
    }
#endif
    xSemaphoreGive(m);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (handler) {
        idf_power_reports_unsubscribe(handler);
    }
#endif
    return result;
}

static esp_err_t run(idf_op_t op)
{
    return submit((idf_command_t){.op = op});
}

static esp_err_t get(idf_op_t op, void *out)
{
    return out ? submit((idf_command_t){.op = op, .out = out}) : ESP_ERR_INVALID_ARG;
}

static esp_err_t set(idf_op_t op, int value)
{
    return submit((idf_command_t){.op = op, .value = value});
}

static esp_err_t write_option(idf_op_t op, wifi_interface_t role, int value)
{
    return submit((idf_command_t){.op = op, .role = role, .value = value});
}

static esp_err_t read_option(idf_op_t op, wifi_interface_t role, void *out)
{
    return out ? submit((idf_command_t){.op = op, .role = role, .out = out}) : ESP_ERR_INVALID_ARG;
}

static net_port_t *port_for(net_role_t role)
{
#ifdef CONFIG_CEDARMAC_STA_ONLY
    return role == NET_PORT_STA ? idf_sta_port() : NULL;
#else
    return role == NET_PORT_STA ? idf_sta_port() : idf_ap_port();
#endif
}

static esp_err_t open_port(net_role_t role, const uint8_t mac[6])
{
    net_port_t *port = port_for(role);
    if (port->iface) {
        return esp_netif_set_mac(port->iface, (uint8_t *)mac);
    }
    return net_port_open(port, role, mac);
}

// Serialize changes with the same start/stop commands that use the ports.
static esp_err_t lock_ports(SemaphoreHandle_t *lock)
{
    if (atomic_load(&worker) == xTaskGetCurrentTaskHandle()) {
        return ESP_ERR_WIFI_WOULD_BLOCK;
    }
    *lock = api_mutex();
    if (!*lock) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(*lock, portMAX_DELAY);
    return ESP_OK;
}

// Called with the API mutex held. Either default constructor or handler
// setter would affect both roles. A live manual interface has already
// skipped its start action, so wait until it stops to change the policy.
static bool manual_port_active(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        net_port_t *port = port_for(i);
        if (port && port->worker && port->manual) {
            return true;
        }
    }
    return false;
}

static esp_netif_t *create_default(net_role_t role)
{
    net_port_t *port = port_for(role);
    SemaphoreHandle_t lock;
    if (!port || lock_ports(&lock) != ESP_OK) {
        return NULL;
    }
    if (ownership[role] == PORT_CUSTOM || manual_port_active()) {
        xSemaphoreGive(lock);
        return NULL;
    }
    uint8_t mac[6];
    if (!port->iface && idf_read_mac(role == NET_PORT_STA ? WIFI_IF_STA : WIFI_IF_AP, mac) == ESP_OK) {
        open_port(role, mac);
    }
    esp_netif_t *iface = port->iface;
    if (iface) {
        ownership[role] = PORT_DEFAULT;
        default_handlers = true;
    }
    xSemaphoreGive(lock);
    return iface;
}

esp_netif_t *esp_netif_create_default_wifi_sta(void) { return create_default(NET_PORT_STA); }
esp_netif_t *esp_netif_create_default_wifi_ap(void) { return create_default(NET_PORT_AP); }

static net_port_t *attached_port(esp_netif_t *iface)
{
    for (unsigned i = 0; i < 2; ++i) {
        net_port_t *port = port_for(i);
        if (port && port->iface == iface) {
            return port;
        }
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    net_port_t *guest = idf_virtual_port();
    if (guest && guest->iface == iface) {
        return guest;
    }
#endif
    return NULL;
}

static esp_err_t attach_port(net_role_t role, esp_netif_t *iface, wifi_netif_driver_t driver)
{
    net_port_t *port = port_for(role);
    if (!port) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!iface) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        if (driver) {
            net_port_restore_driver(iface, err == ESP_ERR_WIFI_WOULD_BLOCK ? attached_port(iface) : NULL);
        }
        return err;
    }
    net_port_t *existing = attached_port(iface);
    if (existing || (driver && driver->base.netif)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        err = net_port_attach(port, role, iface, driver);
    }
    if (err == ESP_OK) {
        ownership[role] = PORT_CUSTOM;
    } else if (driver) {
        net_port_restore_driver(iface, existing);
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t esp_netif_attach_wifi_station(esp_netif_t *iface) { return attach_port(NET_PORT_STA, iface, NULL); }
esp_err_t esp_netif_attach_wifi_ap(esp_netif_t *iface) { return attach_port(NET_PORT_AP, iface, NULL); }

static esp_err_t attach_driver(esp_netif_t *iface, esp_netif_iodriver_handle handle)
{
    wifi_netif_driver_t driver = handle;
    return attach_port(driver->role, iface, driver);
}

wifi_netif_driver_t esp_wifi_create_if_driver(wifi_interface_t role)
{
    if (role != WIFI_IF_STA && role != WIFI_IF_AP) {
        return NULL;
    }
    net_role_t net_role = role == WIFI_IF_STA ? NET_PORT_STA : NET_PORT_AP;
    net_port_t *port = port_for(net_role);
    if (!port) {
        return NULL;
    }
    wifi_netif_driver_t driver = calloc(1, sizeof(*driver));
    if (driver) {
        driver->base.post_attach = attach_driver;
        driver->role = net_role;
        driver->port = port;
    }
    return driver;
}

esp_err_t esp_wifi_get_if_mac(wifi_netif_driver_t driver, uint8_t mac[6])
{
    if (!driver || !mac) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (driver->port != port_for(driver->role)) {
        return esp_netif_get_mac(driver->base.netif, mac);
    }
#endif
    return esp_wifi_get_mac(driver->role == NET_PORT_STA ? WIFI_IF_STA : WIFI_IF_AP, mac);
}

bool esp_wifi_is_if_ready_when_started(wifi_netif_driver_t driver)
{
    return driver && driver->role == NET_PORT_AP;
}

esp_err_t esp_wifi_register_if_rxcb(wifi_netif_driver_t driver, esp_netif_receive_t fn, void *arg)
{
    if (!driver || !fn || !arg) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        return err;
    }
    if (driver->base.netif != arg || driver->port->driver != driver) {
        err = ESP_ERR_INVALID_ARG;
    } else if (!atomic_load(&worker)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        // arg must be the attached interface, so only the callback can change.
        atomic_store(&driver->port->receive, fn);
#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
        atomic_store(&driver->port->nd6_registered, true);
#endif
    }
    xSemaphoreGive(lock);
    return err;
}

void esp_wifi_netif_get_ip6_linklocal_from_mac(esp_ip6_addr_t *ip6, const uint8_t mac[6])
{
    if (!ip6 || !mac) {
        return;
    }
    esp_ip6_addr_t address = {0};
    uint8_t *bytes = (uint8_t *)address.addr;
    bytes[0] = 0xfe;
    bytes[1] = 0x80;
    memcpy(bytes + 8, mac, 3);
    bytes[8] ^= 0x02;
    bytes[11] = 0xff;
    bytes[12] = 0xfe;
    memcpy(bytes + 13, mac + 3, 3);
    *ip6 = address;
}

#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
esp_err_t esp_wifi_netif_set_static_neighbor(wifi_interface_t role, const uint8_t mac[6], bool add)
{
    if (!mac || (unsigned)role >= MAX_WIFI_IFS) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        return err;
    }
    net_port_t *port = role == WIFI_IF_STA ? idf_sta_port() :
                       role == WIFI_IF_AP ? port_for(NET_PORT_AP) : NULL;
    if (!port || !port->iface || !atomic_load(&port->nd6_registered)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        esp_ip6_addr_t address;
        esp_wifi_netif_get_ip6_linklocal_from_mac(&address, mac);
        err = add ? esp_netif_add_static_neighbor(port->iface, &address, mac)
                  : esp_netif_remove_static_neighbor(port->iface, &address);
    }
    xSemaphoreGive(lock);
    return err;
}
#endif

esp_netif_t *esp_netif_create_wifi(wifi_interface_t role, const esp_netif_inherent_config_t *base)
{
    if (!base || !base->if_key || !*base->if_key || atomic_load(&worker) == xTaskGetCurrentTaskHandle()) {
        return NULL;
    }
    esp_netif_config_t config = {.base = base};
    if (role == WIFI_IF_STA) {
        config.stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA;
#ifdef CONFIG_ESP_WIFI_SOFTAP_SUPPORT
    } else if (role == WIFI_IF_AP) {
        config.stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP;
#endif
    } else {
        return NULL;
    }
    esp_netif_t *iface = esp_netif_new(&config);
    if (iface && attach_port(role == WIFI_IF_STA ? NET_PORT_STA : NET_PORT_AP, iface, NULL) != ESP_OK) {
        esp_netif_destroy(iface);
        return NULL;
    }
    return iface;
}

// The SDK's STA and AP setters install shared handlers. The radio task
// already drives ESP-NETIF synchronously, so select those actions at start
// without registering a second copy on the event loop.
static esp_err_t set_default_handlers(net_role_t role)
{
    if (!port_for(role)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        return err;
    }
    if (manual_port_active()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        default_handlers = true;
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t esp_wifi_set_default_wifi_sta_handlers(void) { return set_default_handlers(NET_PORT_STA); }
esp_err_t esp_wifi_set_default_wifi_ap_handlers(void) { return set_default_handlers(NET_PORT_AP); }

static esp_err_t destroy_driver(wifi_netif_driver_t driver)
{
    net_port_t *port = driver->port;
    net_role_t role = driver->role;
    if (driver->base.netif) {
        if (port != port_for(role) || port->worker || esp_netif_is_netif_up(port->iface)) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = net_port_detach(port);
        if (err != ESP_OK) {
            return err;
        }
        ownership[role] = PORT_IMPLICIT;
        if (ownership[NET_PORT_STA] == PORT_IMPLICIT && ownership[NET_PORT_AP] == PORT_IMPLICIT) {
            default_handlers = false;
        }
    }
    // esp_netif_get_io_driver() can also return an embedded handle.
    if (driver != &port->local) {
        free(driver);
    }
    return ESP_OK;
}

void esp_wifi_destroy_if_driver(wifi_netif_driver_t driver)
{
    if (!driver) {
        return;
    }
    SemaphoreHandle_t lock;
    if (lock_ports(&lock) != ESP_OK) {
        return;
    }
    destroy_driver(driver);
    xSemaphoreGive(lock);
}

static esp_err_t clear_port(void *iface, bool destroy)
{
    if (!iface) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        return err;
    }
    net_port_t *port = attached_port(iface);
    err = port ? destroy_driver(port->driver) : ESP_ERR_INVALID_ARG;
    if (err == ESP_OK && destroy) {
        esp_netif_destroy(iface);
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t esp_wifi_clear_default_wifi_driver_and_handlers(void *iface)
{
    return clear_port(iface, false);
}

void esp_netif_destroy_default_wifi(void *iface)
{
    clear_port(iface, true);
}

esp_err_t esp_wifi_ap_get_sta_list_with_ip(const wifi_sta_list_t *clients, wifi_sta_mac_ip_list_t *out)
{
    if (!clients || !out) {
        return ESP_ERR_ESP_NETIF_INVALID_PARAMS;
    }
    const int count = clients->num;
    if (count < 0 || count > ESP_WIFI_MAX_CONN_NUM) {
        return ESP_ERR_ESP_NETIF_INVALID_PARAMS;
    }
    // An implicit AP interface can disappear on stop. Keep it alive through
    // both ESP-NETIF lookups, including when the caller holds an old list.
    SemaphoreHandle_t lock;
    esp_err_t err = lock_ports(&lock);
    if (err != ESP_OK) {
        return err;
    }
    esp_netif_t *ap = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (!ap) {
        xSemaphoreGive(lock);
        return ESP_ERR_ESP_NETIF_IF_NOT_READY;
    }

    out->num = count;
    for (int i = 0; i < count; ++i) {
        esp_netif_pair_mac_ip_t *pair = &out->sta[i];
        memcpy(pair->mac, clients->sta[i].mac, sizeof(pair->mac));
        pair->ip.addr = 0;
    }
    err = esp_netif_dhcps_get_clients_by_mac(ap, count, out->sta);
    if (err == ESP_OK || err == ESP_ERR_NOT_SUPPORTED) {
        // Keep DHCP leases authoritative. A cache miss leaves the address zero.
        for (int i = 0; i < count; ++i) {
            if (!out->sta[i].ip.addr) {
                esp_netif_arp_get_client_by_mac(ap, &out->sta[i]);
            }
        }
        err = ESP_OK;
    }
    xSemaphoreGive(lock);
    return err;
}

esp_err_t idf_open_port(net_role_t role)
{
    net_port_t *port = port_for(role);
    if (!port) {
        return ESP_ERR_WIFI_MODE;
    }
    const uint8_t *mac = idf.mac[role == NET_PORT_STA ? WIFI_IF_STA : WIFI_IF_AP];
    port->manual = ownership[role] == PORT_CUSTOM && !default_handlers;
    atomic_store(&port->drops, 0);
    atomic_store(&port->waits, 0);
    atomic_store(&port->wait_peak_us, 0);
    atomic_store(&port->wait_timeouts, 0);
    atomic_store(&port->no_memory, 0);
    atomic_store(&port->input_no_memory, 0);
    return open_port(role, mac);
}

void idf_release_port(net_role_t role)
{
    net_port_t *port = port_for(role);
    if (!port) {
        return;
    }
    port->worker = NULL;
    if (ownership[role] == PORT_IMPLICIT) {
        net_port_close(port);
    } else if (port->queue) {
        net_port_flush(port);
    }
}

esp_err_t esp_wifi_init(const wifi_init_config_t *c)
{
    if (!c || c->magic != WIFI_INIT_CONFIG_MAGIC) {
        return ESP_ERR_INVALID_ARG;
    }
    // The SDK exposes private dispatch tables and hardware settings in
    // the public initializer. Reject requests we cannot honor, including
    // MAC randomization. Compare fields individually to ignore padding.
    const wifi_init_config_t supported = WIFI_INIT_CONFIG_DEFAULT();
    const wpa_crypto_funcs_t *w = &c->wpa_crypto_funcs;
    if (c->osi_funcs || w->size || w->version || w->hmac_sha256_vector ||
        w->pbkdf2_sha1 || w->aes_128_encrypt || w->aes_128_decrypt ||
        w->omac1_aes_128 || w->ccmp_decrypt || w->ccmp_encrypt || w->aes_gmac ||
        w->sha256_vector || w->aes_wrap || w->aes_unwrap ||
        (unsigned)c->nvs_enable > (unsigned)supported.nvs_enable || c->wifi_task_core_id || c->nano_enable ||
        c->wifi_task_stack_size < supported.wifi_task_stack_size || c->wifi_task_stack_size > 65536 ||
        c->static_rx_buf_num != supported.static_rx_buf_num || c->dynamic_rx_buf_num ||
        c->tx_buf_type || c->static_tx_buf_num || c->dynamic_tx_buf_num || c->cache_tx_buf_num ||
        c->rx_mgmt_buf_type || c->rx_mgmt_buf_num || c->beacon_max_len || c->mgmt_sbuf_num ||
        c->ampdu_rx_enable != supported.ampdu_rx_enable || c->rx_ba_win ||
        c->ampdu_tx_enable != supported.ampdu_tx_enable || c->amsdu_tx_enable ||
        c->csi_enable != supported.csi_enable ||
#ifndef CONFIG_CEDARMAC_KEY_SPLIT
        c->espnow_max_encrypt_num != supported.espnow_max_encrypt_num ||
#endif
        c->feature_caps || (c->sta_disconnected_pm && !supported.sta_disconnected_pm) ||
        c->tx_hetb_queue_num || c->dump_hesigb_enable ||
        c->privacy_enhancements || c->rmac_auto_reset_int) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return submit((idf_command_t){.op = IDF_INIT, .input = c});
}

esp_err_t esp_wifi_deinit(void) { return run(IDF_DEINIT); }
esp_err_t esp_wifi_start(void) { return run(IDF_START); }
esp_err_t esp_wifi_stop(void) { return run(IDF_STOP); }

#ifdef CONFIG_CEDARMAC_SMARTCONFIG
ESP_EVENT_DEFINE_BASE(SC_EVENT);

bool sc_post(smartconfig_event_t event, const void *data, size_t size, bool log)
{
    // Handlers can call the Wi-Fi API. Retry a full queue on the next
    // radio tick without delaying reception or reordering the events.
    if (esp_event_post(SC_EVENT, event, data, size, 0) != ESP_OK) {
        return false;
    }
    if (log) {
        ESP_LOGI("cedarmac", "SmartConfig event %d", (int)event);
    }
    return true;
}

esp_err_t esp_smartconfig_start(const smartconfig_start_config_t *config)
{
    return config ? submit((idf_command_t){.op = IDF_SC_START, .input = config}) : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_smartconfig_stop(void) { return run(IDF_SC_STOP); }
esp_err_t esp_smartconfig_set_type(smartconfig_type_t type) { return set(IDF_SC_TYPE, type); }
esp_err_t esp_smartconfig_fast_mode(bool enable) { return set(IDF_SC_FAST, enable); }

esp_err_t sc_send_ack_start(smartconfig_type_t type, uint8_t token, uint8_t *cellphone_ip)
{
    if (!cellphone_ip) {
        return ESP_ERR_INVALID_ARG;
    }
    sc_ack_t ack = {.type = type, .token = token};
    memcpy(ack.phone, cellphone_ip, sizeof(ack.phone));
    return submit((idf_command_t){.op = IDF_SC_ACK_START, .input = &ack});
}

void sc_send_ack_stop(void)
{
    (void)run(IDF_SC_ACK_STOP);
}

esp_err_t esp_smartconfig_get_rvd_data(uint8_t *data, uint8_t len)
{
    if (!data || !len) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_SC_RESERVED, .out = data, .value = len});
}
#endif
esp_err_t esp_wifi_restore(void) { return run(IDF_RESTORE); }
esp_err_t esp_wifi_connect(void) { return run(IDF_CONNECT); }
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
esp_err_t cedarmac_connect_scanned(const uint8_t bssid[6], uint32_t max_age_ms)
{
    if (!idf_unicast(bssid) || !max_age_ms || max_age_ms > IDF_SCAN_MAX_AGE_MS) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_CONNECT, .input = bssid, .value = max_age_ms});
}
#endif
esp_err_t esp_wifi_disconnect(void) { return run(IDF_DISCONNECT); }
esp_err_t esp_wifi_set_mode(wifi_mode_t mode) { return set(IDF_SET_MODE, mode); }
esp_err_t esp_wifi_get_mode(wifi_mode_t *mode) { return get(IDF_GET_MODE, mode); }
esp_err_t esp_wifi_set_storage(wifi_storage_t storage) { return set(IDF_STORAGE, storage); }
esp_err_t esp_wifi_set_ps(wifi_ps_type_t ps) { return set(IDF_SET_PS, ps); }
esp_err_t esp_wifi_get_ps(wifi_ps_type_t *ps) { return get(IDF_GET_PS, ps); }
esp_err_t esp_wifi_set_dynamic_cs(bool enabled) { return set(IDF_DYNAMIC_CS, enabled); }
esp_err_t esp_wifi_disable_pmf_config(wifi_interface_t role)
{
    return submit((idf_command_t){.op = IDF_DISABLE_PMF, .role = role});
}
esp_err_t esp_wifi_ftm_initiate_session(wifi_ftm_initiator_cfg_t *cfg)
{
    return submit((idf_command_t){.op = IDF_FTM_START, .input = cfg});
}
esp_err_t esp_wifi_ftm_end_session(void) { return run(IDF_FTM_END); }
esp_err_t esp_wifi_ftm_resp_set_offset(int16_t offset_cm) { return set(IDF_FTM_OFFSET, offset_cm); }
esp_err_t esp_wifi_ftm_get_report(wifi_ftm_report_entry_t *report, uint8_t count)
{
    return submit((idf_command_t){.op = IDF_FTM_REPORT, .out = report, .value = count});
}
esp_err_t esp_wifi_force_wakeup_acquire(void) { return run(IDF_WAKE); }
esp_err_t esp_wifi_force_wakeup_release(void) { return run(IDF_RELEASE); }
esp_err_t esp_wifi_connectionless_module_set_wake_interval(uint16_t ms)
{
    return set(IDF_WAKE_INTERVAL, ms);
}
esp_err_t esp_wifi_set_band(wifi_band_t band) { return set(IDF_SET_BAND, band); }
esp_err_t esp_wifi_get_band(wifi_band_t *band) { return get(IDF_GET_BAND, band); }
esp_err_t esp_wifi_set_band_mode(wifi_band_mode_t mode) { return set(IDF_SET_BAND_MODE, mode); }
esp_err_t esp_wifi_get_band_mode(wifi_band_mode_t *mode) { return get(IDF_GET_BAND_MODE, mode); }
esp_err_t esp_wifi_get_event_mask(uint32_t *mask) { return get(IDF_GET_EVENT_MASK, mask); }

int64_t esp_wifi_get_tsf_time(wifi_interface_t role)
{
    int64_t timestamp;
    return read_option(IDF_GET_TSF, role, &timestamp) == ESP_OK ? timestamp : 0;
}

esp_err_t esp_wifi_set_event_mask(uint32_t mask)
{
    return submit((idf_command_t){.op = IDF_SET_EVENT_MASK, .input = &mask});
}

esp_err_t esp_wifi_clear_fast_connect(void)
{
    // ESP-IDF 6.1.1 specifies a no-op. The station keeps no fast-connect
    // cache. The configured channel and RAM profile must stay intact.
    return ESP_OK;
}

esp_err_t esp_wifi_set_vendor_ie(bool enable, wifi_vendor_ie_type_t type,
                                 wifi_vendor_ie_id_t idx, const void *ie)
{
    idf_vendor_request_t slot = {.enable = enable, .type = type, .index = idx, .data = ie};
    return submit((idf_command_t){.op = IDF_SET_VENDOR_IE, .input = &slot});
}

esp_err_t esp_wifi_set_vendor_ie_cb(esp_vendor_ie_cb_t cb, void *ctx)
{
    idf_vendor_hook_t hook = {.callback = cb, .context = ctx};
    return submit((idf_command_t){.op = IDF_SET_VENDOR_CALLBACK, .input = &hook});
}

esp_err_t esp_wifi_statis_dump(uint32_t modules)
{
    // Console I/O can block for many beacon periods. Format the snapshot
    // here after releasing the radio task and the API mutex.
    idf_stats_t snapshot;
    esp_err_t err = get(IDF_GET_STATS, &snapshot);
    return err == ESP_OK ? idf_stats_write(stdout, modules, &snapshot) : err;
}

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
esp_err_t cedarmac_set_key_split(unsigned count)
{
    return count <= WMAC_SHARED_KEYS ? set(IDF_KEY_SPLIT, count) : ESP_ERR_INVALID_ARG;
}

esp_err_t cedarmac_get_key_split(unsigned *ap, unsigned *now)
{
    if (!ap || !now || ap == now) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_KEY_SPLIT, .out = ap, .extra = now});
}
#endif

#ifdef CONFIG_CEDARMAC_IBSS
esp_err_t cedarmac_ibss_start(const cedarmac_ibss_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t seed[6];
    esp_fill_random(seed, sizeof(seed));
    return submit((idf_command_t){.op = IDF_IBSS_START, .input = config, .extra = seed});
}

esp_err_t cedarmac_ibss_get_status(cedarmac_ibss_status_t *status)
{
    return get(IDF_IBSS_STATUS, status);
}
#endif

#ifdef CONFIG_CEDARMAC_WDS
esp_err_t cedarmac_wds_configure(const cedarmac_wds_config_t *config)
{
    return submit((idf_command_t){.op = IDF_WDS_CONFIG, .input = config});
}

esp_err_t cedarmac_wds_transmit(const void *frame, size_t length)
{
    if (!frame || length < 14 || length > STA_MAX_ETHERNET) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_WDS_TX, .input = frame, .value = (int)length});
}

esp_err_t idf_wds_queue(const uint8_t *frame, size_t len)
{
    return net_port_send(idf_sta_port(), frame, len);
}
#endif

#ifdef CONFIG_CEDARMAC_AP_WDS
esp_err_t cedarmac_ap_wds_configure(const cedarmac_ap_wds_config_t *config)
{
    return submit((idf_command_t){.op = IDF_AP_WDS_CONFIG, .input = config});
}
#endif

esp_err_t cedarmac_ap_set_isolation(bool isolated)
{
    return set(IDF_AP_ISOLATION, isolated);
}

esp_err_t cedarmac_ap_get_isolation(bool *isolated)
{
    return get(IDF_AP_ISOLATION, isolated);
}

esp_err_t cedarmac_ap_set_mobility_domain(const uint8_t domain[2])
{
    return submit((idf_command_t){.op = IDF_AP_DOMAIN, .input = domain});
}

esp_err_t cedarmac_sta_get_ft_status(cedarmac_ft_status_t *status)
{
    return get(IDF_STA_FT, status);
}

#ifdef CONFIG_CEDARMAC_STA_RECORDER
esp_err_t cedarmac_sta_recorder_arm(uint32_t freeze_on)
{
    return set(IDF_RECORDER_ARM, freeze_on);
}

esp_err_t cedarmac_sta_recorder_read(cedarmac_sta_record_t *out, size_t capacity,
                                     cedarmac_sta_history_t *status)
{
    if (!status || (capacity && !out)) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned n = capacity > CONFIG_CEDARMAC_STA_RECORDS ? CONFIG_CEDARMAC_STA_RECORDS : capacity;
    return submit((idf_command_t){.op = IDF_RECORDER_READ, .value = n, .out = out, .extra = status});
}
#endif

#ifdef CONFIG_CEDARMAC_LINK_QUALITY
esp_err_t cedarmac_sta_get_link_quality(cedarmac_link_quality_t *out)
{
    return get(IDF_STA_QUALITY, out);
}

esp_err_t cedarmac_ap_get_link_quality(uint16_t aid, cedarmac_link_quality_t *out)
{
    if (!aid || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_QUALITY, .value = aid, .out = out});
}
#endif

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
esp_err_t cedarmac_ap_measure(uint16_t aid, cedarmac_measure_type_t type)
{
    if (!aid || type < CEDARMAC_MEASURE_LINK || type > CEDARMAC_MEASURE_PASSIVE) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_MEASURE, .value = aid, .input = &type});
}

esp_err_t cedarmac_ap_get_measurement(uint16_t aid, cedarmac_measurement_t *result)
{
    if (!aid || !result) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_MEASURE, .value = aid, .out = result});
}
#endif

esp_err_t cedarmac_ap_get_ft_status(uint16_t aid, cedarmac_ft_status_t *status)
{
    if (!aid || !status) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_FT, .value = aid, .out = status});
}

#ifdef CONFIG_CEDARMAC_AP_STATS
esp_err_t cedarmac_ap_get_peer_stats(uint16_t aid, cedarmac_ap_stats_t *stats)
{
    if (!aid || !stats) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_PEER_STATS, .value = aid, .out = stats});
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t cedarmac_ap_get_virtual_peer_stats(const uint8_t mac[6], cedarmac_ap_stats_t *stats)
{
    if (!mac || !idf_unicast(mac) || !stats) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_VIRTUAL_PEER_STATS, .input = mac, .out = stats});
}
#endif

#ifdef CONFIG_CEDARMAC_AP_AIRTIME
esp_err_t cedarmac_ap_set_peer_limit(uint16_t aid, uint32_t association, uint32_t kbps)
{
    if (!aid || !association) {
        return ESP_ERR_INVALID_ARG;
    }
    idf_ap_limit_t limit = {.association = association, .kbps = kbps};
    return submit((idf_command_t){.op = IDF_AP_PEER_LIMIT, .value = aid, .input = &limit});
}
#endif
#endif

esp_err_t cedarmac_ap_set_neighbors(const cedarmac_neighbor_t *entries, size_t count)
{
    if (count > CEDARMAC_MAX_NEIGHBORS || (count && !entries)) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_NEIGHBORS, .input = entries, .value = count});
}

esp_err_t cedarmac_ap_set_btm(bool enabled)
{
    return submit((idf_command_t){.op = IDF_AP_BTM, .value = enabled});
}

esp_err_t cedarmac_ap_request_transition(uint16_t aid)
{
    return aid ? submit((idf_command_t){.op = IDF_AP_TRANSITION, .value = aid}) : ESP_ERR_INVALID_ARG;
}

esp_err_t cedarmac_ap_get_transition(uint16_t aid, cedarmac_transition_t *result)
{
    if (!aid || !result) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_TRANSITION, .value = aid, .out = result});
}

static int mobility_result(esp_err_t err)
{
    if (err == ESP_OK) {
        return 0;
    }
    return err == ESP_ERR_NOT_SUPPORTED || err == ESP_ERR_WIFI_STATE ? -1 : -2;
}

bool esp_wnm_is_btm_supported_connection(void)
{
    return submit((idf_command_t){.op = IDF_BTM}) == ESP_OK;
}

int esp_wnm_send_bss_transition_mgmt_query(enum btm_query_reason reason, const char *candidates,
                                           int cand_list)
{
    idf_btm_query_t q = {.reason = reason, .include_scan = cand_list != 0};
    if (q.reason > REASON_PREMIUM_AP || !idf_btm_parse(&q.candidates, candidates)) {
        return -1;
    }
    return mobility_result(submit((idf_command_t){.op = IDF_BTM, .input = &q}));
}

#ifdef CONFIG_CEDARMAC_MBO
int esp_mbo_update_non_pref_chan(struct non_pref_chan_s *list)
{
    cedarmac_mbo_channels_t channels = {0};
    if (list) {
        if (list->non_pref_chan_num > MBO_CHANNEL_MAX) {
            return -1;
        }
        for (size_t i = 0; i < list->non_pref_chan_num; ++i) {
            const struct non_pref_chan *c = &list->chan[i];
            if (!mbo_add(&channels, c->oper_class, c->chan, c->preference, c->reason)) {
                return -1;
            }
        }
    }
    return submit((idf_command_t){.op = IDF_MBO_CHANNELS, .input = &channels}) == ESP_OK ? 0 : -1;
}

esp_err_t cedarmac_ap_set_mbo(cedarmac_mbo_policy_t policy)
{
    if ((unsigned)policy > CEDARMAC_MBO_DISALLOW_RSSI) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_MBO, .value = policy});
}

esp_err_t cedarmac_ap_get_mbo(uint16_t aid, cedarmac_mbo_peer_t *peer)
{
    if (!aid || !peer) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_MBO, .value = aid, .out = peer});
}
#endif

bool esp_rrm_is_rrm_supported_connection(void)
{
    return submit((idf_command_t){.op = IDF_RRM}) == ESP_OK;
}

int esp_rrm_send_neighbor_report_request(void)
{
    return mobility_result(submit((idf_command_t){.op = IDF_RRM, .value = 1}));
}

esp_err_t cedarmac_roam(const uint8_t *bssid, unsigned channel)
{
    if (channel > STA_MAX_CHANNEL || (bssid && !idf_unicast(bssid))) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_ROAM, .value = channel, .input = bssid});
}

esp_err_t cedarmac_roaming(bool *in_progress)
{
    return get(IDF_ROAMING, in_progress);
}

esp_err_t cedarmac_ap_switch_channel(unsigned channel)
{
    if (!channel || channel > STA_MAX_CHANNEL) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_AP_SWITCH, .value = channel});
}

static esp_err_t set_profile(idf_op_t op, wifi_interface_t role, const wifi_config_t *config)
{
    unsigned generation = idf_profile_generation();
    if (!atomic_load(&worker)) {
        return ESP_ERR_WIFI_NOT_INIT;
    }
    if (atomic_load(&worker) == xTaskGetCurrentTaskHandle()) {
        return ESP_ERR_WIFI_WOULD_BLOCK;
    }
    idf_profile_t prepared;
    esp_err_t err = idf_profile_prepare(role, config, &prepared);
    if (err == ESP_OK) {
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (op == IDF_AP_VIRTUAL) {
            // The radio task resolves inherited values against the live profile.
            prepared.config.ap.channel = config->ap.channel;
            prepared.config.ap.beacon_interval = config->ap.beacon_interval;
            if (!config->ap.max_connection) {
                prepared.config.ap.max_connection = 1;
            }
        }
#endif
        err = submit((idf_command_t){.op = op, .role = role, .input = &prepared,
                                     .profile_generation = generation});
    }
    idf_profile_clear(&prepared);
    return err;
}

esp_err_t esp_wifi_set_config(wifi_interface_t role, wifi_config_t *config)
{
    return set_profile(IDF_SET_CONFIG, role, config);
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t cedarmac_ap_set_virtual(const wifi_config_t *config)
{
    return config ? set_profile(IDF_AP_VIRTUAL, WIFI_IF_AP, config) : run(IDF_AP_VIRTUAL);
}

esp_err_t cedarmac_ap_get_virtual_sta_list(wifi_sta_list_t *list)
{
    return get(IDF_VIRTUAL_CLIENTS, list);
}

esp_err_t cedarmac_ap_deauth_virtual_sta(const uint8_t mac[6])
{
    if (mac && !idf_unicast(mac)) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_VIRTUAL_DEAUTH, .input = mac});
}
#endif

esp_err_t esp_wifi_get_config(wifi_interface_t role, wifi_config_t *config)
{
    return read_option(IDF_GET_CONFIG, role, config);
}

esp_err_t esp_wifi_set_mac(wifi_interface_t role, const uint8_t addr[6])
{
    return addr ? submit((idf_command_t){.op = IDF_SET_MAC, .role = role, .input = addr})
                : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_wifi_get_mac(wifi_interface_t role, uint8_t addr[6])
{
    return read_option(IDF_GET_MAC, role, addr);
}

esp_err_t esp_wifi_config_11b_rate(wifi_interface_t role, bool disable)
{
    return write_option(IDF_SET_11B, role, disable);
}

esp_err_t esp_wifi_set_protocol(wifi_interface_t role, uint8_t mask)
{
    return write_option(IDF_SET_PROTOCOL, role, mask);
}

esp_err_t esp_wifi_get_protocol(wifi_interface_t role, uint8_t *mask)
{
    return read_option(IDF_GET_PROTOCOL, role, mask);
}

esp_err_t esp_wifi_set_protocols(wifi_interface_t role, wifi_protocols_t *protocols)
{
    if (!protocols) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned mask = protocols->ghz_2g;
    // The plural API also accepts the highest supported generation.
    if (mask & WIFI_PROTOCOL_11N) {
        mask |= WIFI_PROTOCOL_11G;
    }
    if (mask & WIFI_PROTOCOL_11G) {
        mask |= WIFI_PROTOCOL_11B;
    }
    return write_option(IDF_SET_PROTOCOL, role, mask);
}

esp_err_t esp_wifi_get_protocols(wifi_interface_t role, wifi_protocols_t *protocols)
{
    if (!protocols) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t mask;
    esp_err_t err = esp_wifi_get_protocol(role, &mask);
    if (err == ESP_OK) {
        *protocols = (wifi_protocols_t){.ghz_2g = mask};
    }
    return err;
}

esp_err_t esp_wifi_set_bandwidth(wifi_interface_t role, wifi_bandwidth_t bw)
{
    return write_option(IDF_SET_WIDTH, role, bw);
}

esp_err_t esp_wifi_get_bandwidth(wifi_interface_t role, wifi_bandwidth_t *bw)
{
    return read_option(IDF_GET_WIDTH, role, bw);
}

esp_err_t esp_wifi_set_bandwidths(wifi_interface_t role, wifi_bandwidths_t *bw)
{
    return bw ? esp_wifi_set_bandwidth(role, bw->ghz_2g) : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_wifi_get_bandwidths(wifi_interface_t role, wifi_bandwidths_t *bw)
{
    if (!bw) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_bandwidth_t width;
    esp_err_t err = esp_wifi_get_bandwidth(role, &width);
    if (err == ESP_OK) {
        *bw = (wifi_bandwidths_t){.ghz_2g = width};
    }
    return err;
}

esp_err_t esp_wifi_set_country(const wifi_country_t *country)
{
    return country ? submit((idf_command_t){.op = IDF_SET_COUNTRY, .input = country}) :
                     ESP_ERR_INVALID_ARG;
}

esp_err_t esp_wifi_get_country(wifi_country_t *country)
{
    return get(IDF_GET_COUNTRY, country);
}

esp_err_t esp_wifi_set_country_code(const char *code, bool ieee80211d_enabled)
{
    return code ? submit((idf_command_t){.op = IDF_SET_COUNTRY_CODE, .input = code,
                                         .value = ieee80211d_enabled}) : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_wifi_get_country_code(char *code)
{
    return get(IDF_GET_COUNTRY_CODE, code);
}

esp_err_t esp_wifi_set_max_tx_power(int8_t power)
{
    return set(IDF_SET_POWER, power);
}

esp_err_t esp_wifi_get_max_tx_power(int8_t *power)
{
    return get(IDF_GET_POWER, power);
}

esp_err_t esp_wifi_config_80211_tx(wifi_interface_t role, wifi_tx_rate_config_t *config)
{
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_RAW_RATE, .role = role, .input = config, .rate_only = false});
}

esp_err_t esp_wifi_config_80211_tx_rate(wifi_interface_t role, wifi_phy_rate_t rate)
{
    wifi_tx_rate_config_t cfg = {.rate = rate, .phymode = wifi_rate_mode(rate)};
    return submit((idf_command_t){.op = IDF_RAW_RATE, .role = role, .input = &cfg, .rate_only = true});
}

esp_err_t esp_wifi_register_80211_tx_cb(esp_wifi_80211_tx_done_cb_t cb)
{
    return submit((idf_command_t){.op = IDF_RAW_CALLBACK, .input = &cb});
}

esp_err_t esp_wifi_80211_tx(wifi_interface_t role, const void *buffer, int len, bool en_sys_seq)
{
    const idf_frame_t frame = {.bytes = buffer, .len = len, .system_sequence = en_sys_seq};
    return submit((idf_command_t){.op = IDF_RAW_TX, .role = role, .input = &frame});
}

esp_err_t esp_wifi_remain_on_channel(wifi_roc_req_t *req)
{
    return req ? submit((idf_command_t){.op = IDF_ROC, .out = req}) : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_wifi_action_tx_req(wifi_action_tx_req_t *req)
{
    return req ? submit((idf_command_t){.op = IDF_ACTION_TX, .out = req}) : ESP_ERR_INVALID_ARG;
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
esp_err_t idf_now_channel(const now_channel_request_t *request)
{
    return submit((idf_command_t){.op = IDF_NOW_CHANNEL, .input = request});
}
#endif

esp_err_t esp_wifi_set_channel(uint8_t primary, wifi_second_chan_t second)
{
    return submit((idf_command_t){.op = IDF_SET_CHANNEL, .value = primary, .input = &second});
}

static esp_err_t channel(idf_op_t op, uint8_t *primary, wifi_second_chan_t *second)
{
    if (!primary || !second) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = op, .out = primary, .extra = second});
}

esp_err_t esp_wifi_get_channel(uint8_t *primary, wifi_second_chan_t *second)
{
    return channel(IDF_GET_CHANNEL, primary, second);
}

esp_err_t esp_wifi_get_home_channel(uint8_t *primary, wifi_second_chan_t *second)
{
    return channel(IDF_GET_HOME, primary, second);
}

esp_err_t esp_wifi_set_inactive_time(wifi_interface_t role, uint16_t sec)
{
    return write_option(IDF_SET_INACTIVE, role, sec);
}

esp_err_t esp_wifi_get_inactive_time(wifi_interface_t role, uint16_t *sec)
{
    return read_option(IDF_GET_INACTIVE, role, sec);
}

esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *info) { return get(IDF_AP_INFO, info); }
esp_err_t esp_wifi_sta_get_aid(uint16_t *aid) { return get(IDF_STA_AID, aid); }
esp_err_t esp_wifi_sta_get_rssi(int *rssi) { return get(IDF_RSSI, rssi); }
esp_err_t esp_wifi_set_rssi_threshold(int32_t rssi) { return set(IDF_RSSI_THRESHOLD, rssi); }

esp_err_t esp_wifi_sta_get_negotiated_phymode(wifi_phy_mode_t *mode)
{
    return get(IDF_PHY_MODE, mode);
}

esp_err_t esp_wifi_ap_get_sta_list(wifi_sta_list_t *list) { return get(IDF_CLIENTS, list); }
esp_err_t esp_wifi_deauth_sta(uint16_t aid) { return set(IDF_DISCONNECT_CLIENT, aid); }

esp_err_t esp_wifi_ap_get_sta_aid(const uint8_t addr[6], uint16_t *aid)
{
    if (!addr || !aid) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_CLIENT_AID, .input = addr, .out = aid});
}

static esp_err_t start_scan(idf_command_t cmd, bool block)
{
    StaticSemaphore_t storage;
    scan_waiter_t w = {0};
    if (block) {
        w.signal = xSemaphoreCreateBinaryStatic(&storage);
    }
    cmd.out = block ? &w : NULL;
    esp_err_t err = submit(cmd);
    if (err == ESP_OK && block) {
        xSemaphoreTake(w.signal, portMAX_DELAY);
        err = w.result;
    }
    return err;
}

esp_err_t esp_wifi_scan_start(const wifi_scan_config_t *config, bool block)
{
    return start_scan((idf_command_t){.op = IDF_SCAN, .input = config}, block);
}

#ifdef CONFIG_CEDARMAC_MULTI_SCAN
esp_err_t cedarmac_scan_ssids_start(const wifi_scan_config_t *config,
                                    const cedarmac_scan_ssid_t *targets, size_t count, bool block)
{
    if (!targets || !count || count > CEDARMAC_SCAN_MAX_SSIDS) {
        return ESP_ERR_INVALID_ARG;
    }
    return start_scan((idf_command_t){.op = IDF_SCAN, .input = config,
                                      .extra = (void *)targets, .value = count}, block);
}
#endif

esp_err_t esp_wifi_set_scan_parameters(const wifi_scan_default_params_t *config)
{
    return submit((idf_command_t){.op = IDF_SET_TIMES, .input = config});
}

esp_err_t esp_wifi_get_scan_parameters(wifi_scan_default_params_t *config)
{
    return get(IDF_GET_TIMES, config);
}

esp_err_t esp_wifi_scan_stop(void) { return run(IDF_CANCEL); }
esp_err_t esp_wifi_scan_get_ap_num(uint16_t *n) { return get(IDF_COUNT, n); }
esp_err_t esp_wifi_clear_ap_list(void) { return run(IDF_CLEAR); }

esp_err_t esp_wifi_scan_get_ap_records(uint16_t *n, wifi_ap_record_t *records)
{
    if (!n || !records) {
        return ESP_ERR_INVALID_ARG;
    }
    return submit((idf_command_t){.op = IDF_RECORDS, .out = records, .extra = n});
}

esp_err_t esp_wifi_scan_get_ap_record(wifi_ap_record_t *record)
{
    return get(IDF_RECORDS, record);
}
