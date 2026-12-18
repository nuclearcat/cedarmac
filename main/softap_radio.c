// SPDX-License-Identifier: MIT
// Original ESP32 SoftAP. The radio task owns the MAC and authenticator.
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"

#include "cedarmac.h"
#include "dot11.h"
#include "esp32_radio.h"
#include "softap.h"
#include "tx_dma.h"

#ifdef CONFIG_CEDARMAC_AP_OPEN
#define SOFTAP_SSID CONFIG_CEDARMAC_AP_SSID
#define SOFTAP_CHANNEL CONFIG_CEDARMAC_AP_CHANNEL
#define AP_SECURITY "open"
#elif defined(CEDARMAC_AP_PROFILE)
#include "../softap.local.h"
#define AP_SECURITY "WPA2-CCMP"
#else
#error "Configure a separate AP with python3 tools/configure.py --softap 'AP name' or explicitly enable open mode"
#endif

_Static_assert(sizeof(SOFTAP_SSID) >= 2 && sizeof(SOFTAP_SSID) <= STA_MAX_SSID + 1,
               "SoftAP SSID must have 1 to 32 bytes");
_Static_assert(SOFTAP_CHANNEL >= 1 && SOFTAP_CHANNEL <= 11, "SoftAP channel must be 1..11");
extern void tx_pwctrl_background(int enable, int update);
extern void bb_wdt_timeout_clear(void);
extern void noise_check_loop(int enable, int update);
#ifdef CONFIG_CEDARMAC_AP_PAGE
esp_err_t softap_page_start(void);
#endif

static const char *TAG = "cedarmac-ap";
static TaskHandle_t worker;
static QueueHandle_t outbound;
static esp_netif_t *netif;
static softap_t *ap;
static esp_timer_handle_t beacon_alarm;
static DMA_ATTR rx_queue_t rx;
static DMA_ATTR uint8_t rx_buffers[RX_POOL][RX_BUFFER_SIZE];
static DMA_ATTR tx_dma_t tx;
static DMA_ATTR uint8_t frame[1600];
_Static_assert(sizeof(frame) >= STA_MAX_TX + TX_TAILROOM, "AP TX tailroom");
static tx_frame_t current;
static softap_tx_t meta;
static unsigned retries, completions, beacons, probes, received, failures, dropped;

static void alarm_fired(void *arg)
{
    xTaskNotify(worker, 0, eNoAction);
}

static void client_event(softap_event_t event, unsigned aid)
{
    static const char *names[] = {
        [AP_AUTHENTICATED] = "authenticated", [AP_ASSOCIATED] = "associated",
        [AP_ONLINE] = "online", [AP_LEFT] = "left",
    };
    ESP_LOGI(TAG, "Client %u %s", aid, names[event]);
}

static void lease(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_assigned_ip_to_client_t *event = data;
    if (event->esp_netif == netif) {
        ESP_LOGI(TAG, "DHCP lease issued");
    }
}

static esp_err_t transmit(void *handle, void *buffer, size_t len)
{
    if (len < 14 || len > STA_MAX_ETHERNET) {
        return ESP_ERR_INVALID_SIZE;
    }
    sta_ethernet_t packet = {.bytes = malloc(len), .len = len};
    if (!packet.bytes) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(packet.bytes, buffer, len);
    if (xQueueSend(outbound, &packet, 0) != pdTRUE) {
        free(packet.bytes);
        return ESP_ERR_NO_MEM;
    }
    xTaskNotify(worker, 0, eNoAction);
    return ESP_OK;
}

static esp_err_t transmit_wrap(void *handle, void *buffer, size_t len, void *netstack_buffer)
{
    return transmit(handle, buffer, len);
}

static void free_rx(void *handle, void *buffer)
{
    free(buffer);
}

static void deliver(sta_ethernet_t eth)
{
    // ESP-NETIF takes ownership and releases through free_rx.
    if (esp_netif_receive(netif, eth.bytes, eth.len, eth.bytes) != ESP_OK) {
        ++dropped;
    }
}

static void receive(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    ++received;
    softap_receive(ap, f, len, stripped, esp_timer_get_time());
}

static void drain(void)
{
    static uint8_t scratch[RX_MAX_PPDU];
    unsigned drained = 0;
    while (drained < RX_POOL) {
        const uint8_t *bytes;
        size_t len;
        unsigned count = rx_collect(rx.head, scratch, &bytes, &len);
        if (!count) {
            break;
        }
        if (!rx_unpack(bytes, len, receive)) {
            ++dropped;
        }
        ESP_ERROR_CHECK(esp32_radio_recycle(&rx, count));
        drained += count;
    }
    if (drained >= RX_POOL) {
        xTaskNotify(worker, 0, eNoAction);
    }
    sta_ethernet_t packet;
    for (unsigned i = 0; i < 12 && xQueueReceive(outbound, &packet, 0); ++i) {
        if (!softap_ethernet(ap, packet.bytes, packet.len)) {
            ++dropped;
        }
        free(packet.bytes);
    }
}

static bool launch(void)
{
    return tx_dma_ap(ESP32_WMAC, &tx, &current, meta.key_slot, retries, esp_random());
}

static void complete(void)
{
    tx_events_t events = tx_dma_events(ESP32_WMAC);
    tx_completion_t status;
    if (!tx_dma_finish(ESP32_WMAC, &tx, TXQ_CTRL, events, &status)) {
        return;
    }
    if (++completions % 5 == 0) {
        tx_pwctrl_background(1, 0);
    }
    unsigned limit = frame[RA] & 1 ? 0 : TX_RETRY_LIMIT;
    tx_result_t outcome = tx_result(status.pmd, status.collision || status.timeout, retries,
                                    limit, meta.epoch, softap_epoch(ap));
    if (outcome == TX_RETRY) {
        ++retries;
        if (launch()) {
            return;
        }
    }
    failures += outcome != TX_ACKED;
}

static void pump(int64_t now)
{
    if (tx.busy[TXQ_CTRL]) {
        return;
    }
    size_t len = softap_next_tx(ap, now, frame, &meta);
    if (!len) {
        return;
    }
    current = (tx_frame_t){.payload = frame, .len = len, .rate = meta.rate};
    retries = 0;
    if (!launch()) {
        ++failures;
        return;
    }
    probes += frame[0] == FC_PROBE_RESP;
    if (frame[0] == FC_BEACON) {
        ++beacons;
        // The next TBTT is anchored to a 100 TU boundary. IRQs from
        // normal data can also wake the task before this timer fires.
        esp_timer_stop(beacon_alarm);
        int64_t delay = now + SOFTAP_BEACON_US - now % SOFTAP_BEACON_US - esp_timer_get_time();
        ESP_ERROR_CHECK(esp_timer_start_once(beacon_alarm, delay > 0 ? delay : 1));
    }
}

static softap_config_t profile = {
    .ssid = SOFTAP_SSID, .channel = SOFTAP_CHANNEL, .max_clients = CONFIG_CEDARMAC_AP_CLIENTS,
    .deliver = deliver, .event = client_event,
#ifdef CONFIG_CEDARMAC_AP_HIDDEN
    .hidden = true,
#endif
#ifdef CEDARMAC_AP_PROFILE
    .pmk = softap_pmk,
#endif
};

static void radio(void *arg)
{
    ESP_ERROR_CHECK(esp32_radio_init());
    ESP_ERROR_CHECK(esp32_radio_tune(profile.channel, 0));
    for (unsigned i = 0; i < WMAC_AP_SLOTS; ++i) {
        wmac_remove_ap_key(ESP32_WMAC, i);
    }
    // Both the receiver address and BSSID belong to this AP.
    wmac_filter(ESP32_WMAC, profile.mac, profile.mac);
    ap = softap_create(&profile);
    ESP_ERROR_CHECK(ap ? ESP_OK : ESP_FAIL);
    rx_queue_init(&rx, rx_buffers);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx.head;
    intr_handle_t interrupt;
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&interrupt));
    esp_netif_action_start(netif, NULL, 0, NULL);
    esp_netif_dhcp_status_t status;
    ESP_ERROR_CHECK(esp_netif_dhcps_get_status(netif, &status));
    ESP_ERROR_CHECK(status == ESP_NETIF_DHCP_STARTED ? ESP_OK : ESP_FAIL);
#ifdef CONFIG_CEDARMAC_AP_PAGE
    ESP_ERROR_CHECK(softap_page_start());
#endif
    ESP_LOGI(TAG, "Ready %s, channel %u, limit %u, DHCP server active", AP_SECURITY,
             profile.channel, profile.max_clients);
    int64_t report = esp_timer_get_time() + 10000000;
    int64_t noise = esp_timer_get_time() + noise_period_us(SOFTAP_BEACON_TU);
    for (;;) {
        complete();
        drain();
        int64_t now = esp_timer_get_time();
        softap_tick(ap, now);
        pump(now);
        if (now >= noise) {
            noise_check_loop(1, 1);
            noise = now + noise_period_us(SOFTAP_BEACON_TU);
        }
        if (now >= report) {
            ESP_LOGI(TAG, "Beacons %u, probe replies %u, RX %u, TX %u, failed %u, dropped %u",
                     beacons, probes, received, completions, failures, dropped);
            report = now + 10000000;
        }
        uint32_t cause = 0;
        xTaskNotifyWait(0, UINT32_MAX, &cause, pdMS_TO_TICKS(20));
        if (cause & 0x800) {
            bb_wdt_timeout_clear();
        }
        if (cause & 0x600000) {
            ESP_LOGW(TAG, "DMA error flags %08x", (unsigned)cause);
        }
    }
}

esp_err_t cedarmac_softap_start(void)
{
    if (worker || netif) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(esp_read_mac(profile.mac, ESP_MAC_WIFI_SOFTAP), TAG, "Read AP MAC");
    outbound = xQueueCreate(12, sizeof(sta_ethernet_t));
    if (!outbound) {
        return ESP_ERR_NO_MEM;
    }
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    base.if_desc = "cedarmac-ap";
    const esp_netif_driver_ifconfig_t driver = {
        .handle = &profile, .transmit = transmit, .transmit_wrap = transmit_wrap,
        .driver_free_rx_buffer = free_rx,
    };
    const esp_netif_config_t config = {
        .base = &base, .driver = &driver, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP,
    };
    netif = esp_netif_new(&config);
    if (!netif) {
        vQueueDelete(outbound);
        return ESP_ERR_NO_MEM;
    }
    esp_timer_create_args_t alarm = {.callback = alarm_fired, .name = "ap-beacon"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&alarm, &beacon_alarm), TAG, "Create AP timer");
    ESP_RETURN_ON_ERROR(esp_netif_set_mac(netif, profile.mac), TAG, "Set AP MAC");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                                                  lease, NULL), TAG, "Register lease event");
    if (xTaskCreatePinnedToCore(radio, "cedarmac-ap", 16384, NULL, 22, &worker, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
