// SPDX-License-Identifier: MIT
// Original ESP32 SoftAP. The radio task owns the MAC and authenticator.
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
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
#include "net_port.h"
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
#ifdef CONFIG_CEDARMAC_AP_PAGE
esp_err_t softap_page_start(void);
#endif

enum { AP_BACKLOG = 12 };
static const char *TAG = "cedarmac-ap";
static net_port_t port;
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
static struct reports {
    bool qos, ht_tx, ht_rx;
} reported[SOFTAP_MAX_CLIENTS + 1];

static void alarm_fired(void *arg)
{
    xTaskNotify(port.worker, 0, eNoAction);
}

static void client_event(softap_event_t event, unsigned aid)
{
    static const char *names[] = {
        [AP_AUTHENTICATED] = "authenticated", [AP_ASSOCIATED] = "associated",
        [AP_ONLINE] = "online", [AP_LEFT] = "left",
    };
    if (event == AP_ASSOCIATED) {
        reported[aid] = (struct reports){0};
    }
    ESP_LOGI(TAG, "Client %u %s", aid, names[event]);
}

static void lease(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_assigned_ip_to_client_t *event = data;
    if (event->esp_netif == port.iface) {
        ESP_LOGI(TAG, "DHCP lease issued");
    }
}

static void deliver(sta_ethernet_t eth)
{
    if (!net_port_input(&port, eth.bytes, eth.len)) {
        ++dropped;
    }
}

static void receive(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    ++received;
    if (phy.aggregate || (phy.ht && (phy.wide || phy.mcs > 7))) {
        ++dropped;
        return;
    }
    unsigned aid = softap_receive(ap, f, len, stripped, esp_timer_get_time());
    if (aid && phy.ht && !reported[aid].ht_rx) {
        reported[aid].ht_rx = true;
        ESP_LOGI(TAG, "Client %u HT20 RX delivered MCS%u", aid, phy.mcs);
    }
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
        xTaskNotify(port.worker, 0, eNoAction);
    }
    for (unsigned i = 0; i < AP_BACKLOG; ++i) {
        net_packet_t *packet = net_port_take(&port);
        if (!packet) {
            break;
        }
        if (!softap_ethernet(ap, packet->bytes, packet->length)) {
            ++dropped;
        }
        free(packet);
    }
}

static bool launch(void)
{
    current.rate = tx_attempt_rate(meta.rates, retries, current.len);
    return tx_dma_ap(ESP32_WMAC, &tx, &current, meta.key_slot, retries, esp_random());
}

static void complete(void)
{
    tx_events_t events = tx_dma_events(ESP32_WMAC);
    tx_completion_t status;
    if (!tx_dma_finish(ESP32_WMAC, &tx, TXQ_CTRL, events, &status)) {
        return;
    }
    ++completions;
    esp32_radio_tx_complete();
    unsigned limit = frame[RA] & 1 ? 0 : tx_retry_limit(meta.rates);
    tx_result_t outcome = tx_result(status.pmd, status.collision || status.timeout, retries,
                                    limit, meta.epoch, softap_epoch(ap));
    if (outcome == TX_RETRY) {
        ++retries;
        if (launch()) {
            return;
        }
    }
    failures += outcome != TX_ACKED;
    softap_tx_complete(ap, &meta, retries, outcome == TX_ACKED);
    if (outcome != TX_ACKED || frame[0] != FC_QOS_DATA || !meta.aid ||
        meta.epoch != softap_epoch(ap)) {
        return;
    }
    if (!reported[meta.aid].qos) {
        reported[meta.aid].qos = true;
        unsigned rate = tx_tenths_mbps(current.rate, false);
        ESP_LOGI(TAG, "Client %u acknowledged QoS data, TID %u, %u.%u Mbit/s",
                 meta.aid, frame[HEADER], rate / 10, rate % 10);
    }
    if (current.rate >= TX_HT && !reported[meta.aid].ht_tx) {
        reported[meta.aid].ht_tx = true;
        ESP_LOGI(TAG, "Client %u HT20 TX acknowledged MCS%u", meta.aid, current.rate & 7);
    }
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
    current = (tx_frame_t){.payload = frame, .len = len};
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
#ifdef CONFIG_CEDARMAC_AP_WMM
    .wmm = true,
#endif
#ifdef CONFIG_CEDARMAC_AP_HT20
    .ht20 = true,
#endif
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
    esp_netif_action_start(port.iface, NULL, 0, NULL);
    esp_netif_dhcp_status_t status;
    ESP_ERROR_CHECK(esp_netif_dhcps_get_status(port.iface, &status));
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
            esp32_radio_check_noise(NULL);
            noise = now + noise_period_us(SOFTAP_BEACON_TU);
        }
        if (now >= report) {
            ESP_LOGI(TAG, "Beacons %u, probe replies %u, RX %u, TX %u, failed %u, dropped %u",
                     beacons, probes, received, completions, failures, dropped);
            report = now + 10000000;
        }
        uint32_t cause = 0;
        xTaskNotifyWait(0, UINT32_MAX, &cause, pdMS_TO_TICKS(20));
        esp32_radio_handle_irq(cause);
    }
}

esp_err_t cedarmac_softap_start(void)
{
    if (port.worker || port.iface) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(esp_read_mac(profile.mac, ESP_MAC_WIFI_SOFTAP), TAG, "Read AP MAC");
    ESP_RETURN_ON_ERROR(net_port_open(&port, profile.mac, AP_BACKLOG, 0), TAG, "Create AP interface");
    esp_timer_create_args_t alarm = {.callback = alarm_fired, .name = "ap-beacon"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&alarm, &beacon_alarm), TAG, "Create AP timer");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                                                  lease, NULL), TAG, "Register lease event");
    if (xTaskCreatePinnedToCore(radio, "cedarmac-ap", 16384, NULL, 22, &port.worker, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
