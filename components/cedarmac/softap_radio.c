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
#ifdef CONFIG_CEDARMAC_RX_INFO
#include "rx_services.h"
#endif
#include "dot11.h"
#include "esp32_radio.h"
#include "net_port.h"
#ifdef CONFIG_CEDARMAC_ESPNOW
#include "now_radio.h"
#endif
#include "softap.h"
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
#include "radio_phy.h"
#endif
#include "softap_radio.h"
#include "tx_dma.h"

#ifdef CONFIG_CEDARMAC_IDF_API
#include <string.h>
#include "idf_driver.h"
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
#include "virtual_ap.h"
#endif
#define AP_SECURITY (profile.pwe ? (profile.pmk ? "WPA2/WPA3" : "WPA3-SAE") : \
                     profile.pmk ? "WPA2-CCMP" : "open")
static int8_t client_rssi[SOFTAP_MAX_CLIENTS + 1], rx_rssi;
#else
#ifdef CONFIG_CEDARMAC_AP_OPEN
#define SOFTAP_SSID CONFIG_CEDARMAC_AP_SSID
#define SOFTAP_CHANNEL CONFIG_CEDARMAC_AP_CHANNEL
#define AP_SECURITY "open"
#elif defined(CEDARMAC_AP_PROFILE)
#include "../../softap.local.h"
#define AP_SECURITY "WPA2-CCMP"
#else
#error "Configure a separate AP with python3 tools/configure.py --softap 'AP name' or explicitly enable open mode"
#endif

_Static_assert(sizeof(SOFTAP_SSID) >= 2 && sizeof(SOFTAP_SSID) <= STA_MAX_SSID + 1,
               "SoftAP SSID must have 1 to 32 bytes");
_Static_assert(SOFTAP_CHANNEL >= 1 && SOFTAP_CHANNEL <= 11, "SoftAP channel must be 1..11");
#endif
#ifdef CONFIG_CEDARMAC_AP_PAGE
esp_err_t softap_page_start(void);
#endif

static const char *TAG = "cedarmac-ap";
static net_port_t port;
static softap_t *ap;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
// This state owns a live interface. The saved profile has a longer
// lifetime and survives failed starts as well as normal radio stops.
static struct virtual_radio {
    softap_t *bss, *sender;
    net_port_t port;
    esp_netif_ip_info_t primary_ip, ip;
    int8_t rssi[SOFTAP_MAX_CLIENTS + 1];
    bool started;
} *second;
#endif
static esp_timer_handle_t beacon_alarm;
static int64_t next_report;
#ifdef CONFIG_CEDARMAC_SOFTAP
static WORD_ALIGNED_ATTR rx_queue_t rx;
#endif
static DMA_ATTR tx_dma_t tx;
enum { AP_TX_BYTES = 1600 };
_Static_assert(AP_TX_BYTES >= TX_DELIMITER + STA_MAX_TX + TX_TAILROOM, "AP TX tailroom");
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
static WORD_ALIGNED_ATTR uint8_t buffers[2][AP_TX_BYTES];
static uint8_t *const frame = buffers[0] + TX_DELIMITER;
static DMA_ATTR mac_desc_t tail;
static struct {
    tx_ampdu_t state;
    tx_frame_t frames[2];
    softap_tx_t meta[2];
    bool submitted;
} pair;
#else
static WORD_ALIGNED_ATTR uint8_t frame[AP_TX_BYTES];
#endif
static tx_frame_t current;
static softap_tx_t meta;
static unsigned retries, completions, beacons, probes, received, failures, dropped;
static struct reports {
    bool qos, ht_tx, ht_rx;
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    uint8_t aggregated;
#endif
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
#ifdef CONFIG_CEDARMAC_IDF_API
    softap_client_t c;
    if (softap_client(ap, aid, &c) && c.associated) {
        if (event == AP_ASSOCIATED) {
            client_rssi[aid] = rx_rssi;
            wifi_event_ap_staconnected_t joined = {.aid = aid};
            memcpy(joined.mac, c.mac, 6);
            idf_event(WIFI_EVENT_AP_STACONNECTED, &joined, sizeof(joined));
        } else if (event == AP_LEFT) {
            wifi_event_ap_stadisconnected_t left = {.aid = aid, .reason = c.leave_reason};
            memcpy(left.mac, c.mac, 6);
            idf_event(WIFI_EVENT_AP_STADISCONNECTED, &left, sizeof(left));
        }
    }
#endif
    ESP_LOGI(TAG, "Client %u %s", aid, names[event]);
}

#ifndef CONFIG_CEDARMAC_IDF_API
static void lease(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_assigned_ip_to_client_t *event = data;
    if (event->esp_netif == port.iface) {
        ESP_LOGI(TAG, "DHCP lease issued");
    }
}
#endif

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static bool local_frame(const net_port_t *net, const uint8_t *bytes, size_t len, bool incoming)
{
    const esp_netif_ip_info_t *ip = net == &port ? &second->primary_ip : &second->ip;
    return virtual_ap_local(bytes, len, ip->ip.addr, ip->netmask.addr, incoming);
}

static void second_event(softap_event_t event, unsigned aid)
{
    // ESP-IDF's AP events lack a BSSID. Keep those events primary-only.
    if (event == AP_ASSOCIATED) {
        second->rssi[aid] = rx_rssi;
    }
}

static void second_observe(unsigned aid, const rx_mpdu_t *mpdu)
{
    second->rssi[aid] = (3 * second->rssi[aid] + mpdu->phy.rssi) / 4;
}
#endif

static void deliver_to(net_port_t *net, sta_ethernet_t eth)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second && !local_frame(net, eth.bytes, eth.len, true)) {
        free(eth.bytes);
        ++dropped;
        return;
    }
#endif
    if (!net_port_input(net, eth.bytes, eth.len)) {
        ++dropped;
    }
}

static void deliver(sta_ethernet_t eth)
{
    deliver_to(&port, eth);
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static void second_deliver(sta_ethernet_t eth)
{
    deliver_to(&second->port, eth);
}

#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
static bool second_ba(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    return wmac_block_ack(ESP32_WMAC, slot, peer, tid, start);
}
#endif
#endif

#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
static bool configure_ba(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    return wmac_ap_block_ack(ESP32_WMAC, WMAC_AP_INTERFACE, slot, peer, tid, start);
}
#endif

static void observe(unsigned aid, const rx_mpdu_t *mpdu)
{
    rx_phy_t phy = mpdu->phy;
#ifdef CONFIG_CEDARMAC_IDF_API
    client_rssi[aid] = (3 * client_rssi[aid] + phy.rssi) / 4;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    link_rx(softap_quality(ap, aid), phy, esp_timer_get_time());
#endif
#endif
    if (phy.ht && !reported[aid].ht_rx) {
        reported[aid].ht_rx = true;
        ESP_LOGI(TAG, "Client %u HT%u RX delivered MCS%u", aid, phy.wide ? 40 : 20, phy.mcs);
    }
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    if (phy.aggregate) {
        unsigned tid = mpdu->bytes[data_address_end(mpdu->bytes)] & 15;
        if (!(reported[aid].aggregated & (1u << tid))) {
            reported[aid].aggregated |= 1u << tid;
            ESP_LOGI(TAG, "Client %u RX A-MPDU TID %u delivered MCS%u", aid, tid, phy.mcs);
        }
    }
#endif
}

void softap_radio_receive(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    if (!ap) {
        return;
    }
    ++received;
#ifndef CONFIG_CEDARMAC_AP_RX_AMPDU
    if (phy.aggregate) {
        ++dropped;
        return;
    }
#endif
    if (phy.ht && ((phy.wide && !softap_secondary(ap)) || phy.mcs > 7)) {
        ++dropped;
        return;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    rx_rssi = phy.rssi;
#endif
    int64_t now = esp_timer_get_time();
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        // A broadcast probe can match either hardware bank. Each MAC
        // checks both addresses and the requested SSID before replying.
        bool probe = len && f[0] == FC_PROBE_REQ;
        if ((phy.interfaces & 1) || probe) {
            softap_receive_phy(second->bss, f, len, stripped, phy, now);
        }
        if (!(phy.interfaces & 2) && !probe) {
            return;
        }
    }
#endif
    softap_receive_phy(ap, f, len, stripped, phy, now);
}

#ifdef CONFIG_CEDARMAC_SOFTAP
#ifdef CONFIG_CEDARMAC_RX_INFO
static void notify_radio(void)
{
    xTaskNotify(port.worker, 0, eNoAction);
}
#endif

static void drain_rx(void)
{
    unsigned drained = 0;
    while (drained < RX_POOL) {
        uint8_t *bytes;
        size_t len;
        unsigned count = rx_collect(&rx, &bytes, &len);
        if (!count) {
            break;
        }
#ifdef CONFIG_CEDARMAC_RX_INFO
        rx_services_read(&bytes, &len, SOFTAP_CHANNEL, softap_secondary(ap));
#endif
        if (!rx_unpack(bytes, len, softap_radio_receive)) {
            ++dropped;
        }
        ESP_ERROR_CHECK(esp32_radio_recycle(&rx, count));
        drained += count;
    }
    if (drained >= RX_POOL) {
        xTaskNotify(port.worker, 0, eNoAction);
    }
}
#endif

static void drain_net(softap_t *bss, net_port_t *net)
{
    for (unsigned i = 0; i < NET_PORT_AP_DEPTH; ++i) {
        // Only this task consumes the queue. Leave the head in place
        // until the destination can accept it, without another copy.
        net_packet_t *packet;
        if (xQueuePeek(net->queue, &packet, 0) != pdPASS) {
            break;
        }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (second && !local_frame(net, packet->bytes, packet->length, false)) {
            ++dropped;
            free(net_port_take(net));
            continue;
        }
#endif
        softap_tx_result_t result = softap_ethernet(bss, packet->bytes, packet->length);
        if (result == SOFTAP_TX_DEFERRED) {
            break;
        }
        if (result == SOFTAP_TX_DROPPED) {
            ++dropped;
        }
        free(net_port_take(net));
    }
}

// Keep the owner of an in-flight frame through retries and completion.
// Single-AP builds have only one possible owner.
static softap_t *tx_owner(void)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    return second ? second->sender : ap;
#else
    return ap;
#endif
}

static unsigned sender_interface(void)
{
    return tx_owner() == ap ? WMAC_AP_INTERFACE : 0;
}

static bool launch(void)
{
    current.rate = tx_attempt_rate(meta.rates, retries, current.len);
    bool started = tx_dma_ap(ESP32_WMAC, &tx, &current, sender_interface(), meta.key_slot,
                             meta.wide, retries, esp_random());
#ifdef CONFIG_CEDARMAC_AP_STATS
    softap_tx_submission(tx_owner(), &meta, retries, started);
#endif
    return started;
}

#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
// Never assign another PN until all holes have been retried in sequence.
// An association change discards both pending members.
static void retry_members(void)
{
    unsigned next;
    while ((next = tx_ampdu_retry(&pair.state, pair.meta[0].epoch, softap_epoch(tx_owner())))) {
        meta = pair.meta[next - 1];
        current = pair.frames[next - 1];
        retries = pair.submitted ? 1 : 0;
        if (launch()) {
            return;
        }
        ++failures;
    }
}

static bool send_pair(int64_t now)
{
    ht_link_t link;
    uint8_t *member = buffers[1] + TX_DELIMITER;
    size_t n = softap_next_member(tx_owner(), &meta, now, member, &pair.meta[1], &link);
    if (!n) {
        return false;
    }
    current.rate = meta.rates.rate[0];
    pair.meta[0] = meta;
    pair.frames[0] = current;
    pair.frames[1] = (tx_frame_t){.payload = member, .len = n, .rate = current.rate};
    pair.state = (tx_ampdu_t){.count = 2, .tid = meta.tid, .first_seq = le16(frame + SEQUENCE) >> 4};
    pair.submitted = tx_dma_ap_aggregate(ESP32_WMAC, &tx, &tail, pair.frames, 2, &link,
                                        sender_interface(), meta.key_slot, esp_random());
    pair.state.in_flight = pair.submitted;
#ifdef CONFIG_CEDARMAC_AP_STATS
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
    tx_member_t first = tx_member_layout(current.len, pair.state.first_seq, current.rate, &link, false);
    meta.wire_len = first.span + TX_DELIMITER + n;
#endif
    softap_tx_submission(tx_owner(), &meta, 0, pair.submitted);
#endif
    if (!pair.submitted) {
        // The full chain was rejected before DMA took ownership. Use
        // the two already encrypted packets as ordinary MPDUs.
        pair.state.retry_mask = 3;
        retry_members();
    }
    return true;
}

static void finish_pair(tx_result_t result, const tx_completion_t *status)
{
    if (meta.epoch != softap_epoch(tx_owner())) {
        result = TX_FAILED;
    }
    unsigned acked = tx_ampdu_complete(&pair.state, result, status->ba_info, status->ba_low,
                                       status->ba_high);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    cedarmac_link_quality_t *q = softap_quality(tx_owner(), meta.aid);
    if (q && q->association == meta.association) {
        link_tx(q, current.rate, meta.wide, 0, acked, result == TX_FAILED ? 2 : 0, esp_timer_get_time());
    }
#endif
    softap_block_ack_result(tx_owner(), &meta, acked);
    softap_tx_complete(tx_owner(), &meta, 0, acked == 2);
    if (result == TX_FAILED) {
        failures += 2;
    }
    retry_members();
}
#endif

static void complete(void)
{
    tx_events_t events = tx_dma_ap_events(ESP32_WMAC);
    tx_completion_t status;
    if (!tx_dma_finish(ESP32_WMAC, &tx, TXQ_AP, events, &status)) {
        return;
    }
    ++completions;
    esp32_radio_tx_complete();
    const uint8_t *sent = current.payload;
    unsigned limit = sent[RA] & 1 ? 0 : tx_retry_limit(meta.rates);
    tx_result_t outcome = tx_result(status.pmd, status.collision || status.timeout, retries,
                                    limit, meta.epoch, softap_epoch(tx_owner()));
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    if (pair.state.in_flight) {
        finish_pair(outcome, &status);
        return;
    }
#endif
    if (outcome == TX_RETRY) {
        ++retries;
        if (launch()) {
            return;
        }
    }
    failures += outcome != TX_ACKED;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    // A failed retry launch has no completion and used no airtime.
    softap_quality_tx(tx_owner(), &meta, current.rate, retries - (outcome == TX_RETRY),
                      outcome == TX_ACKED, esp_timer_get_time());
#endif
    softap_tx_complete(tx_owner(), &meta, retries, outcome == TX_ACKED);
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    size_t n = softap_next_fragment(tx_owner(), &meta, frame, outcome == TX_ACKED);
    if (n) {
        current.len = n;
        retries = 0;
        if (!launch()) {
            ++failures;
            softap_next_fragment(tx_owner(), &meta, frame, false);
        }
        return;
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    if (pair.state.retry_mask) {
        retry_members();
        return;
    }
#endif
    if (tx_owner() != ap || outcome != TX_ACKED || sent[0] != FC_QOS_DATA || !meta.aid ||
        meta.epoch != softap_epoch(tx_owner())) {
        return;
    }
    if (!reported[meta.aid].qos) {
        reported[meta.aid].qos = true;
        unsigned rate = tx_tenths_mbps(current.rate, meta.wide);
        ESP_LOGI(TAG, "Client %u acknowledged QoS data, TID %u, %u.%u Mbit/s",
                 meta.aid, sent[data_address_end(sent)] & 7, rate / 10, rate % 10);
    }
    if (current.rate >= TX_HT && !reported[meta.aid].ht_tx) {
        reported[meta.aid].ht_tx = true;
        ESP_LOGI(TAG, "Client %u HT%u TX acknowledged MCS%u",
                 meta.aid, meta.wide ? 40 : 20, current.rate & 7);
    }
}

static void pump(int64_t now)
{
    if (tx.busy[TXQ_AP]) {
        return;
    }
    size_t len;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        len = softap_pair_next(ap, second->bss, &second->sender, now, frame, &meta);
    } else
#endif
    {
        len = softap_next_tx(ap, now, frame, &meta);
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    if (tx_owner() == ap) {
        len = idf_vendor_append(frame, len, STA_MAX_TX);
    }
#endif
    if (!len) {
        return;
    }
    current = (tx_frame_t){.payload = frame, .len = len};
    retries = 0;
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    if (meta.aid && send_pair(now)) {
        return;
    }
#endif
    if (!launch()) {
        ++failures;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        softap_next_fragment(tx_owner(), &meta, frame, false);
#endif
        return;
    }
    probes += frame[0] == FC_PROBE_RESP;
    if (frame[0] == FC_BEACON) {
        ++beacons;
        int64_t deadline = softap_next_beacon(ap);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
        if (second && softap_next_beacon(second->bss) < deadline) {
            deadline = softap_next_beacon(second->bss);
        }
#endif
        esp_timer_stop(beacon_alarm);
        int64_t delay = deadline - esp_timer_get_time();
        ESP_ERROR_CHECK(esp_timer_start_once(beacon_alarm, delay > 0 ? delay : 1));
    }
}

#ifdef CONFIG_CEDARMAC_IDF_API
static softap_config_t profile;
static bool netif_started;

static void probe_event(const uint8_t mac[6])
{
    wifi_event_ap_probe_req_rx_t event = {.rssi = rx_rssi};
    memcpy(event.mac, mac, 6);
    idf_event(WIFI_EVENT_AP_PROBEREQRECVED, &event, sizeof(event));
}

void idf_ap_country(void)
{
    const wifi_country_t *c = &idf.country;
    unsigned count = c->nchan;
    if (c->schan + count > STA_MAX_CHANNEL + 1) {
        count = STA_MAX_CHANNEL + 1 - c->schan;
    }
    uint8_t body[] = {c->cc[0], c->cc[1], c->cc[2], c->schan, count, c->max_tx_power};
    const uint8_t *country = memcmp(c->cc, "01", 2) ? body : NULL;
    softap_set_country(ap, idf.channels, country);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        softap_set_country(second->bss, idf.channels, country);
    }
#endif
}

net_port_t *idf_ap_port(void)
{
    return &port;
}

static esp_err_t clients(softap_t *bss, const int8_t *rssi, wifi_sta_list_t *list,
                         const uint8_t *mac, uint16_t *aid)
{
    _Static_assert(SOFTAP_MAX_CLIENTS <= ESP_WIFI_MAX_CONN_NUM, "ESP-IDF AP station list capacity");
    if (list) {
        *list = (wifi_sta_list_t){0};
    }
    for (unsigned i = 1; i <= SOFTAP_MAX_CLIENTS; ++i) {
        softap_client_t c;
        if (!softap_client(bss, i, &c) || !c.associated) {
            continue;
        }
        if (list) {
            wifi_sta_info_t *info = &list->sta[list->num++];
            memcpy(info->mac, c.mac, 6);
            info->rssi = rssi[i];
            info->phy_11b = !!(c.rates & 0x0f);
            info->phy_11g = !!(c.rates & 0xff00);
            info->phy_11n = c.ht;
        } else if (!memcmp(mac, c.mac, 6)) {
            *aid = i;
            return ESP_OK;
        }
    }
    return list ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t idf_clients(wifi_sta_list_t *list, const uint8_t *mac, uint16_t *aid)
{
    return clients(ap, client_rssi, list, mac, aid);
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
net_port_t *idf_virtual_port(void)
{
    return second ? &second->port : NULL;
}

esp_err_t idf_virtual_clients(wifi_sta_list_t *list, const uint8_t *disconnect)
{
    if (list) {
        return clients(second->bss, second->rssi, list, NULL, NULL);
    }
    uint16_t aid = 0;
    if (disconnect && clients(second->bss, second->rssi, NULL, disconnect, &aid) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    return softap_disconnect(second->bss, aid) ? ESP_OK : ESP_ERR_INVALID_ARG;
}
#endif

void softap_radio_inactive(uint16_t seconds)
{
    softap_set_inactive(ap, seconds);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        softap_set_inactive(second->bss, seconds);
    }
#endif
}

esp_err_t idf_disconnect_client(uint16_t aid)
{
    return softap_disconnect(ap, aid) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t idf_ap_neighbors(const cedarmac_neighbor_t *entries, size_t count)
{
    return softap_set_neighbors(ap, entries, count) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

esp_err_t idf_ap_btm(bool enabled)
{
    return softap_set_btm(ap, enabled) ? ESP_OK : ESP_ERR_WIFI_STATE;
}

#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
esp_err_t idf_ap_measure(unsigned aid, const cedarmac_measure_type_t *type, cedarmac_measurement_t *result)
{
    int64_t now = esp_timer_get_time();
    if (result) {
        return softap_measurement(ap, aid, result, now) ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    return softap_measure(ap, aid, *type, radio_phy_power() / 4, now) ? ESP_OK : ESP_ERR_WIFI_STATE;
}
#endif

#ifdef CONFIG_CEDARMAC_MBO
esp_err_t idf_ap_mbo(unsigned value, cedarmac_mbo_peer_t *peer)
{
    if (peer) {
        return softap_get_mbo(ap, value, peer) ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    return softap_set_mbo(ap, value) ? ESP_OK : ESP_ERR_WIFI_STATE;
}
#endif

esp_err_t idf_ap_transition(unsigned aid, cedarmac_transition_t *result)
{
    if (result) {
        return softap_transition_result(ap, aid, result) ? ESP_OK : ESP_ERR_NOT_FOUND;
    }
    return softap_transition(ap, aid, esp_timer_get_time()) ? ESP_OK : ESP_ERR_WIFI_STATE;
}

esp_err_t idf_ap_ft(unsigned aid, cedarmac_ft_status_t *status)
{
    softap_client_t client;
    if (!softap_client(ap, aid, &client) || !client.online) {
        return ESP_ERR_NOT_FOUND;
    }
    *status = client.ft;
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_LINK_QUALITY
esp_err_t idf_ap_quality(unsigned aid, cedarmac_link_quality_t *out)
{
    cedarmac_link_quality_t *q = softap_quality(ap, aid);
    if (!q) {
        return ESP_ERR_NOT_FOUND;
    }
    *out = *q;
    out->rssi_dbm = client_rssi[aid];
    return ESP_OK;
}
#endif

#ifdef CONFIG_CEDARMAC_AP_STATS
esp_err_t idf_ap_peer_stats(unsigned aid, cedarmac_ap_stats_t *out)
{
    return softap_peer_stats(ap, aid, out) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
esp_err_t idf_virtual_peer_stats(const uint8_t mac[6], cedarmac_ap_stats_t *out)
{
    uint16_t aid;
    if (clients(second->bss, second->rssi, NULL, mac, &aid) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }
    return softap_peer_stats(second->bss, aid, out) ? ESP_OK : ESP_ERR_NOT_FOUND;
}
#endif

#ifdef CONFIG_CEDARMAC_AP_AIRTIME
esp_err_t idf_ap_peer_limit(unsigned aid, const idf_ap_limit_t *limit)
{
    return softap_peer_limit(ap, aid, limit->association, limit->kbps) ? ESP_OK : ESP_ERR_NOT_FOUND;
}
#endif
#endif

void idf_ap_stats(idf_stats_t *s)
{
    s->ap_queue = uxQueueMessagesWaiting(port.queue);
    s->ap_drops = atomic_load(&port.drops);
    s->ap_rx = received;
    s->ap_tx_done = completions;
    s->ap_beacons = beacons;
    s->ap_failures = failures;
    s->ap_discarded = dropped;
    s->tx_busy += tx.busy[TXQ_AP];
}

bool softap_radio_idle(void)
{
    // A beacon may still own the DMA slot when the stop command
    // arrives. Reap its completion before releasing the AP buffers.
    int64_t until = esp_timer_get_time() + 20000;
    while (tx.busy[TXQ_AP]) {
        complete();
        if (tx.busy[TXQ_AP]) {
            if (esp_timer_get_time() >= until) {
                return false;
            }
            vTaskDelay(1);
        }
    }
    return true;
}

void softap_radio_stop(void)
{
    if (beacon_alarm) {
        esp_timer_stop_blocking(beacon_alarm, portMAX_DELAY);
        esp_timer_delete(beacon_alarm);
        beacon_alarm = NULL;
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        if (second->started) {
            esp_netif_action_stop(second->port.iface, NULL, 0, NULL);
        }
        if (second->bss) {
            softap_destroy(second->bss);
        }
        if (wmac_bss_capacity(0)) {
            wmac_filter(ESP32_WMAC, NULL, NULL);
            wmac_clear_ap_keys(ESP32_WMAC, 0);
        }
        second->port.worker = NULL;
        net_port_close(&second->port);
        free(second);
        second = NULL;
    }
#endif
    if (ap) {
        if (netif_started) {
            esp_netif_action_stop(port.iface, NULL, 0, NULL);
            netif_started = false;
        }
        softap_destroy(ap);
        ap = NULL;
        wmac_clear_ap_keys(ESP32_WMAC, WMAC_AP_INTERFACE);
        wmac_ap_filter(ESP32_WMAC, NULL);
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    wmac_partition_aps(0);
#endif
    idf_release_port(NET_PORT_AP);
    profile = (softap_config_t){0};
    tx = (tx_dma_t){0};
    retries = completions = beacons = probes = received = failures = dropped = 0;
}
#else
static softap_config_t profile = {
    .ssid = SOFTAP_SSID, .channel = SOFTAP_CHANNEL, .max_clients = CONFIG_CEDARMAC_AP_CLIENTS,
    .gtk_rekey_interval = 3600,
    .deliver = deliver, .event = client_event,
#ifdef CONFIG_CEDARMAC_AP_RELAY
    .relay = true,
#endif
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
    .pmk = softap_pmk, .pmf = CEDAR_PMF_OPTIONAL,
#endif
};

uint8_t softap_radio_channel(void)
{
    return SOFTAP_CHANNEL;
}
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW
const uint8_t *softap_radio_mac(void)
{
    return profile.mac;
}

tx_sequences_t *softap_radio_sequences(void)
{
    return ap ? &tx.seq : NULL;
}
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
static softap_config_t make_profile(const idf_profile_t *p)
{
    return (softap_config_t){
        .ssid = p->ssid,
        .pmk = p->auth == WIFI_AUTH_WPA2_PSK || p->auth == WIFI_AUTH_WPA2_WPA3_PSK ? p->pmk : NULL,
        .owe = p->auth == WIFI_AUTH_OWE,
        .password = p->pwe ? p->config.ap.password : NULL, .pwe = p->pwe,
        .pmf = idf_profile_pmf(&p->config.ap.pmf_cfg),
        .mobility_domain = p->ap_ft ? p->domain : NULL,
        .ft_local = p->ap_ft && p->pwe ? &idf.ft_local : NULL,
#ifdef CONFIG_CEDARMAC_AP_RELAY
        .relay = p->ap_relay,
#endif
        .channel = p->config.ap.channel, .max_clients = p->config.ap.max_connection,
        .beacon_interval = p->config.ap.beacon_interval, .dtim_period = p->config.ap.dtim_period,
        .gtk_rekey_interval = p->config.ap.gtk_rekey_interval,
        .channels = idf.channels, .secondary = idf.ap_secondary,
        .hidden = p->config.ap.ssid_hidden, .wmm = true,
        .ht20 = idf.protocol[WIFI_IF_AP] & WIFI_PROTOCOL_11N,
        .disable_11b = idf.disable_11b[WIFI_IF_AP],
#ifdef CONFIG_CEDARMAC_AP_AIRTIME
        .clock_us = esp_timer_get_time,
#endif
        .deliver = deliver, .event = client_event, .on_probe = probe_event,
    };
}
#endif

#ifndef CONFIG_CEDARMAC_IDF_API
void softap_radio_abandon(void)
{
    esp_event_handler_unregister(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, lease);
    if (beacon_alarm) {
        esp_timer_delete(beacon_alarm);
        beacon_alarm = NULL;
    }
    net_port_close(&port);
}
#endif

esp_err_t softap_radio_prepare(void)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    profile = make_profile(&idf.profiles[WIFI_IF_AP]);
#ifdef CONFIG_CEDARMAC_AP_WDS
    profile.wds = idf.ap_wds.count ? &idf.ap_wds : NULL;
#endif
    memcpy(profile.mac, idf.mac[WIFI_IF_AP], 6);
    ESP_RETURN_ON_ERROR(idf_open_port(NET_PORT_AP), TAG, "Create AP interface");
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (idf_dual_ap()) {
        second = calloc(1, sizeof(*second));
        if (!second) {
            return ESP_ERR_NO_MEM;
        }
        ESP_RETURN_ON_ERROR(net_port_open_virtual(&second->port, idf.mac[WIFI_IF_STA], port.iface,
                                                  &second->primary_ip, &second->ip), TAG, "Create second AP interface");
    }
#endif
#else
    if (port.worker || port.iface) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(esp_read_mac(profile.mac, ESP_MAC_WIFI_SOFTAP), TAG, "Read AP MAC");
    ESP_RETURN_ON_ERROR(net_port_open(&port, NET_PORT_AP, profile.mac),
                        TAG, "Create AP interface");
#endif
    esp_timer_create_args_t alarm = {.callback = alarm_fired, .name = "ap-beacon"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&alarm, &beacon_alarm), TAG, "Create AP timer");
#ifndef CONFIG_CEDARMAC_IDF_API
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT,
                                                  lease, NULL), TAG, "Register lease event");
#endif
    return ESP_OK;
}

static esp_err_t start_netif(void)
{
    net_port_action(&port, esp_netif_action_start);
    esp_netif_dhcp_status_t status;
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_get_status(port.iface, &status), TAG, "Check DHCP server");
#ifndef CONFIG_CEDARMAC_IDF_API
    ESP_RETURN_ON_FALSE(status == ESP_NETIF_DHCP_STARTED, ESP_FAIL, TAG, "Start DHCP server");
#endif
#ifdef CONFIG_CEDARMAC_AP_PAGE
    ESP_ERROR_CHECK(softap_page_start());
#endif
    ESP_LOGI(TAG, "Ready %s, channel %u, limit %u, DHCP server %s", AP_SECURITY,
             profile.channel, profile.max_clients, status == ESP_NETIF_DHCP_STARTED ? "active" : "off");
    next_report = esp_timer_get_time() + 10000000;
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_IDF_API
// Match the SDK's AP_START before NETIF_UP ordering.
void idf_ap_netif_start(void)
{
    if (port.manual) {
        return;
    }
    netif_started = true;
    ESP_ERROR_CHECK_WITHOUT_ABORT(start_netif());
}
#endif

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static esp_err_t start_second(void)
{
    softap_config_t cfg = make_profile(&idf.virtual_ap->profile);
    memcpy(cfg.mac, idf.mac[WIFI_IF_STA], 6);
    cfg.virtual_ap = true;
    cfg.deliver = second_deliver;
    cfg.event = second_event;
    cfg.on_probe = NULL;
    cfg.observe = second_observe;
    cfg.uapsd = profile.uapsd;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    cfg.fragment_threshold = profile.fragment_threshold;
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    cfg.tx_ampdu = profile.tx_ampdu;
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    cfg.configure_ba = second_ba;
#endif
    second->sender = ap;
    second->bss = softap_create(&cfg);
    if (!second->bss) {
        return ESP_FAIL;
    }
    second->port.worker = port.worker;
    esp_netif_action_start(second->port.iface, NULL, 0, NULL);
    second->started = true;
    esp_netif_dhcp_status_t status;
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_get_status(second->port.iface, &status), TAG, "Check second DHCP server");
    ESP_RETURN_ON_FALSE(status == ESP_NETIF_DHCP_STARTED, ESP_FAIL, TAG, "Start second DHCP server");
    unsigned tu = profile.beacon_interval ? profile.beacon_interval : SOFTAP_BEACON_TU;
    idf.virtual_ap->tsf_origin = esp_timer_get_time();
    wmac_pair_tsf(ESP32_WMAC, tu * 1024u / 2);
    return softap_pair_start(ap, second->bss, idf.virtual_ap->tsf_origin) ? ESP_OK : ESP_ERR_INVALID_STATE;
}
#endif

esp_err_t softap_radio_start(uint8_t channel)
{
    // A station reconnect must preserve clients, the GTK and DHCP leases.
    if (ap) {
        return profile.channel == channel ? ESP_OK : ESP_ERR_INVALID_STATE;
    }
    if (!sta_in_channels(profile.channels ? profile.channels : STA_DEFAULT_CHANNELS, channel) ||
        !port.iface) {
        return ESP_ERR_INVALID_ARG;
    }
    port.worker = xTaskGetCurrentTaskHandle();
    profile.channel = channel;
    profile.observe = observe;
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    profile.fragment_threshold = CONFIG_CEDARMAC_FRAGMENT_THRESHOLD;
#endif
#ifdef CONFIG_CEDARMAC_AP_UAPSD
    profile.uapsd = true;
#endif
#ifdef CONFIG_CEDARMAC_AP_TX_AMPDU
    profile.tx_ampdu = true;
    pair.state = (tx_ampdu_t){0};
#endif
#ifdef CONFIG_CEDARMAC_AP_RX_AMPDU
    profile.configure_ba = configure_ba;
#endif
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (idf_dual_ap()) {
        const idf_profile_t *other = &idf.virtual_ap->profile;
        unsigned limit = other->auth == WIFI_AUTH_OPEN ? 1 : other->config.ap.max_connection;
        if (!wmac_partition_aps(limit)) {
            return ESP_ERR_INVALID_ARG;
        }
        wmac_clear_ap_keys(ESP32_WMAC, 0);
    }
#endif
    wmac_clear_ap_keys(ESP32_WMAC, WMAC_AP_INTERFACE);
    ap = softap_create(&profile);
    if (!ap) {
        return ESP_FAIL;
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        ESP_RETURN_ON_ERROR(start_second(), TAG, "Start second AP");
        wmac_filter(ESP32_WMAC, idf.mac[WIFI_IF_STA], idf.mac[WIFI_IF_STA]);
    }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    idf_ap_country();
    softap_radio_inactive(idf.inactive[WIFI_IF_AP]);
#endif
#if defined(CONFIG_CEDARMAC_APSTA) || defined(CONFIG_CEDARMAC_IDF_API)
    wmac_ap_filter(ESP32_WMAC, profile.mac);
#else
    wmac_filter(ESP32_WMAC, profile.mac, profile.mac);
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    return ESP_OK;
#else
    return start_netif();
#endif
}

void softap_radio_service(void)
{
    if (!ap) {
        return;
    }
    complete();
    drain_net(ap, &port);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        drain_net(second->bss, &second->port);
    }
#endif
    int64_t now = esp_timer_get_time();
    softap_tick(ap, now);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (second) {
        softap_tick(second->bss, now);
    }
#endif
#ifdef CONFIG_CEDARMAC_AP_HT40
    if (profile.secondary && !softap_secondary(ap)) {
        if (tx.busy[TXQ_AP]
#ifdef CONFIG_CEDARMAC_ESPNOW
            || !now_radio_idle()
#endif
        ) {
            return;
        }
#ifdef CONFIG_CEDARMAC_IDF_API
        if (idf.transmitting || idf_radio_tune(profile.channel) != ESP_OK) {
            return;
        }
        idf_ap_narrowed();
#else
        if (esp32_radio_tune(profile.channel, 0) != ESP_OK) {
            return;
        }
#endif
        profile.secondary = 0;
        now = esp_timer_get_time();
    }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    if (idf.ap_target && !idf.transmitting && softap_switch_due(ap, idf.ap_target,
                                          idf.profiles[WIFI_IF_AP].config.ap.csa_count, now)) {
        if (tx.busy[TXQ_AP] || !now_radio_idle()) {
            return;
        }
        bool tuned = idf_radio_tune(idf.ap_target) == ESP_OK;
        if (tuned) {
            profile.channel = idf.ap_target;
        } else {
            ESP_LOGE(TAG, "AP channel switch failed");
        }
        softap_switched(ap, tuned);
        idf_ap_switched(tuned);
        now = esp_timer_get_time();
    }
#endif
    pump(now);
    if (now >= next_report) {
        ESP_LOGI(TAG, "Beacons %u, probe replies %u, RX %u, TX %u, failed %u, dropped %u",
                 beacons, probes, received, completions, failures, dropped);
        next_report = now + 10000000;
    }
}

#ifdef CONFIG_CEDARMAC_SOFTAP
static void radio(void *arg)
{
    ESP_ERROR_CHECK(esp32_radio_init());
#ifdef CONFIG_CEDARMAC_AP_HT40
    profile.secondary = ht_secondary(profile.channel, STA_DEFAULT_CHANNELS);
#endif
    ESP_ERROR_CHECK(esp32_radio_tune(profile.channel, profile.secondary));
    rx_queue_init(&rx);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx.head;
    intr_handle_t interrupt;
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&interrupt));
    ESP_ERROR_CHECK(softap_radio_start(profile.channel));
#ifdef CONFIG_CEDARMAC_ESPNOW
    // Keep the beacon timer anchored to TBTT when a retry is due first.
    esp_timer_handle_t now_alarm;
    const esp_timer_create_args_t alarm = {.callback = alarm_fired, .name = "ap-now"};
    ESP_ERROR_CHECK(esp_timer_create(&alarm, &now_alarm));
#endif
    int64_t noise = esp_timer_get_time() + noise_period_us(SOFTAP_BEACON_TU);
    for (;;) {
        drain_rx();
        softap_radio_service();
#ifdef CONFIG_CEDARMAC_ESPNOW
        now_radio_service(NULL, &tx.seq);
#endif
        int64_t now = esp_timer_get_time();
        if (now >= noise) {
            esp32_radio_check_noise(NULL);
            noise = now + noise_period_us(SOFTAP_BEACON_TU);
        }
        uint32_t cause = 0;
#ifdef CONFIG_CEDARMAC_ESPNOW
        radio_wait_on(now_alarm, now_radio_plan().edge, pdMS_TO_TICKS(20), &cause);
#else
        xTaskNotifyWait(0, UINT32_MAX, &cause, pdMS_TO_TICKS(20));
#endif
        esp32_radio_handle_irq(cause);
#ifdef CONFIG_CEDARMAC_RX_INFO
        rx_services_sync(ESP32_WMAC);
#endif
    }
}

esp_err_t cedarmac_softap_start(void)
{
    if (port.worker) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = softap_radio_prepare();
    if (err == ESP_OK &&
        xTaskCreatePinnedToCore(radio, "cedarmac-ap", 16384, NULL, 22, &port.worker, 0) != pdPASS) {
        err = ESP_ERR_NO_MEM;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SoftAP startup failed: %s", esp_err_to_name(err));
        softap_radio_abandon();
        return err;
    }
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_init(notify_radio);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_attach(NULL, profile.mac, notify_radio);
    now_home(profile.channel, false, true);
#endif
    return ESP_OK;
}
#endif
