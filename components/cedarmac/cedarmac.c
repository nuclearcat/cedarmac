// SPDX-License-Identifier: MIT
#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_intr_alloc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#ifdef CONFIG_CEDARMAC_DFS_REPORT
#include "esp_pm.h"
#endif

#include "cedarmac.h"
#include "dot11.h"
#include "data_header.h"
#ifdef CONFIG_CEDARMAC_ESPNOW
#include "now_radio.h"
#elif defined(CONFIG_CEDARMAC_DISCONNECTED_SLEEP)
#include "now_window.h"
#endif
#ifdef CONFIG_CEDARMAC_RX_INFO
#include "rx_services.h"
#endif
#if defined(CONFIG_CEDARMAC_APSTA) || (defined(CONFIG_CEDARMAC_IDF_API) && !defined(CONFIG_CEDARMAC_STA_ONLY))
#define WITH_SOFTAP
#include "softap.h"
#include "softap_radio.h"
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
#include "power_save.h"
#include "radio_phy.h"
#endif
#if defined(CONFIG_CEDARMAC_MODEM_SLEEP) || defined(CONFIG_CEDARMAC_ESPNOW) || defined(CONFIG_CEDARMAC_BT_COEX)
#define WITH_WAKE_TIMER
#include "radio_wait.h"
#endif
#include "esp32_radio.h"
#include "net_port.h"
#include "station.h"
#include "tx_dma.h"

static station_t sta;
static uint8_t tuned_secondary;

#ifdef CONFIG_CEDARMAC_IDF_API
#include "idf_driver.h"
#ifdef CONFIG_CEDARMAC_BT_COEX
#include "idf_coex.h"
#endif
#ifdef CONFIG_CEDARMAC_AIRKISS
#include "smartconfig.h"
#endif
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
#include "promiscuous.h"
#endif
#include "esp_phy_init.h"
#include "radio_phy.h"
#define NETWORK_MODE (personal_uses_sae(sta.security) || \
                      idf.profiles[WIFI_IF_STA].auth == WIFI_AUTH_WPA3_PSK ? "WPA3" : \
                      idf.profiles[WIFI_IF_STA].auth == WIFI_AUTH_OWE ? "OWE" : \
                      idf.profiles[WIFI_IF_STA].auth == WIFI_AUTH_WPA2_PSK ? "WPA2" : \
                      idf.profiles[WIFI_IF_STA].auth == WIFI_AUTH_WPA_PSK ? "WPA" : "open")
static _Atomic(TaskHandle_t) radio_worker;
#elif defined(CEDARMAC_PRIVATE_PROFILE)
#include "../../wifi.local.h"
#ifdef CEDARMAC_SAVED_NETWORKS
#define NETWORK_MODE (sta.networks.list[sta.networks.index].mode == PERSONAL_WPA2 ? "WPA2" : "WPA")
#else
#define NETWORK_MODE (TEST_SECURITY == PERSONAL_WPA2 ? "WPA2" : "WPA")
#endif
#else
#define TEST_SSID CONFIG_CEDARMAC_SSID
#define TEST_CHANNEL CONFIG_CEDARMAC_CHANNEL
#define NETWORK_MODE "open"
#endif

#define CLIENT_TAG "cedarmac"
#define DMA_BUFFER_SIZE 1600
#define TX_WAIT_MS 50

_Static_assert(TX_PREFIX + STA_MAX_TX + TX_TAILROOM <= DMA_BUFFER_SIZE, "TX slot is too small");
_Static_assert(RX_PREFIX + 2 * STA_MAX_TX <= RX_BUFFER_SIZE, "two frames must fit one RX slot");
_Static_assert(RX_PREFIX + 4 + 32 + CEDARMAC_MAX_AMSDU + 16 + 3 <= RX_MAX_PPDU,
               "RX completion must fit one A-MSDU");
#ifndef CONFIG_CEDARMAC_IDF_API
_Static_assert(sizeof(TEST_SSID) > 1 && sizeof(TEST_SSID) <= STA_MAX_SSID + 1,
               "CedarMAC test SSID must be 1 to 32 bytes");
#endif
#if defined(CONFIG_CEDARMAC_APSTA) && !defined(CONFIG_CEDARMAC_APSTA_FIXED) && \
    !defined(CONFIG_CEDARMAC_SCAN_FALLBACK)
_Static_assert(TEST_CHANNEL <= STA_SCAN_CHANNELS,
               "Shared AP and station require channel 0..11, scan fallback or a fixed AP channel");
#endif

// DMA buffers and their descriptors must remain in internal, word-aligned RAM.
// Static payload buffers live in the original ESP32's internal DRAM
// .bss. They need word alignment for DMA. DMA_ATTR would also put
// their zero-filled contents in the application image.
static WORD_ALIGNED_ATTR rx_queue_t rx_queue;
static DMA_ATTR tx_dma_t tx;
static WORD_ALIGNED_ATTR uint8_t control_buf[DMA_BUFFER_SIZE];
#ifdef CONFIG_CEDARMAC_TX_AMPDU
// Two full slots also accommodate up to eight small frames. The
// descriptors and payloads stay valid until all retries have finished.
static WORD_ALIGNED_ATTR uint8_t data_buf[2 * (TX_PREFIX + DMA_BUFFER_SIZE)];
static WORD_ALIGNED_ATTR mac_desc_t data_tail[TX_BA_LIMIT - 1];
static tx_frame_t members[TX_BA_LIMIT];
static tx_ampdu_t aggregate;
static uint8_t eligible_tids;
#else
static WORD_ALIGNED_ATTR uint8_t data_buf[TX_PREFIX + DMA_BUFFER_SIZE];
#endif
static tx_frame_t control_frame, data_frame;
static tx_rates_t data_rates;
static tx_feedback_t feedback;
static uint32_t data_epoch, noise_us;
static unsigned data_attempt;
static uint32_t control_epoch;
static unsigned control_attempt, key_retries;
static bool initial_key_reply;
static int64_t next_noise_us;
static net_port_t port;
static bool link_up;
static uint8_t tuned_channel;
static int64_t next_scan_log, scan_started_ms;
static unsigned scan_probes;
#ifdef CONFIG_CEDARMAC_DISCONNECTED_SLEEP
static int64_t scan_wait_start_us, scan_off_us;
#endif
static int64_t next_protected_log;
static int64_t next_dhcp_check;
static unsigned rx_frames, rx_beacons, tx_frames, tx_failed;
static unsigned rx_protected, rx_delivered, rx_netif_drops;
static unsigned tx_retries, tx_collisions, tx_timeouts, power_checks;
static unsigned ht_acked, ht_rx, ht_missed, ht_rx_mcs, ht_tx_mcs;
static unsigned rx_ampdu, rx_amsdu, rx_chains, rx_invalid;
static uint8_t received_tids;
#ifdef CONFIG_CEDARMAC_TX_AMSDU
static unsigned tx_amsdu;
#endif
static intr_handle_t mac_interrupt;

#ifdef CONFIG_CEDARMAC_PS_MAX_MODEM
#define DEFAULT_SLEEP_POLICY CEDARMAC_PS_MAX_MODEM
#else
#define DEFAULT_SLEEP_POLICY CEDARMAC_PS_MIN_MODEM
#endif

#ifdef WITH_WAKE_TIMER
static esp_timer_handle_t wake_timer;

static void wake_radio(void *arg)
{
    // The API may run just the AP, with no station port.
    xTaskNotify(arg ? (TaskHandle_t)arg : port.worker, 0, eNoAction);
}
#endif

#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
static atomic_bool has_ip;
#ifndef CONFIG_CEDARMAC_IDF_API
static _Atomic(cedarmac_ps_t) requested_policy = DEFAULT_SLEEP_POLICY;
#endif
static power_save_t ps;
static int64_t sleep_until, ps_since, next_ps_log, off_us, longest_us;
static unsigned cycles, local_wakes;
static uint8_t dtim_period;
static bool null_pending;

static cedarmac_ps_t effective_policy(void)
{
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss) {
        return CEDARMAC_PS_NONE;
    }
#endif
#ifdef CONFIG_CEDARMAC_RX_INFO
    if (rx_services_active()) {
        return CEDARMAC_PS_NONE;
    }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    if (idf_ap() || idf.scanning || idf.wake_locks || idf.transmitting || idf_visit_busy()) {
        return CEDARMAC_PS_NONE;
    }
    return idf.ps == WIFI_PS_MAX_MODEM ? CEDARMAC_PS_MAX_MODEM :
           idf.ps == WIFI_PS_MIN_MODEM ? CEDARMAC_PS_MIN_MODEM : CEDARMAC_PS_NONE;
#else
    return atomic_load(&requested_policy);
#endif
}

static const char *policy_name(cedarmac_ps_t policy)
{
    return policy == CEDARMAC_PS_MAX_MODEM ? "max" :
           policy == CEDARMAC_PS_MIN_MODEM ? "min" : "off";
}

#ifndef CONFIG_CEDARMAC_IDF_API
static void ip_status(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_STA_GOT_IP && ((ip_event_got_ip_t *)data)->esp_netif == port.iface) {
        atomic_store(&has_ip, true);
    } else if (id == IP_EVENT_STA_LOST_IP) {
        atomic_store(&has_ip, false);
        xTaskNotify(port.worker, 0, eNoAction);
    }
}
#endif

static void delivery_beacon(sta_tim_t tim)
{
    dtim_period = tim.period;
#ifdef CONFIG_CEDARMAC_UAPSD
    if (ps.uapsd && ps.uapsd != sta.ht.uapsd) {
        ps_activity(&ps, esp_timer_get_time());
    }
    ps.uapsd = sta.ht.uapsd;
#endif
    ps_beacon(&ps, tim, sta.listen_interval, esp_timer_get_time());
}
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW
static void sync_beacon(uint64_t timestamp, int8_t rssi)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    idf_beacon(timestamp, rssi);
#endif
    now_sync(esp_timer_get_time(), timestamp, sta.beacon_interval_tu);
}
#endif

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void prepare_rx(void)
{
    rx_queue_init(&rx_queue);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx_queue.head;
}

#ifdef CONFIG_CEDARMAC_RX_AMPDU
static bool configure_ba(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    _Static_assert((unsigned)STA_RX_AGREEMENTS <= WMAC_STA_BA_SLOTS, "Missing Block ACK slot");
    return wmac_block_ack(ESP32_WMAC, slot, peer, tid, start);
}
#endif

static bool start_tx(tx_queue_t queue, const tx_frame_t *frame, unsigned attempt)
{
    if (sta_tx_paused(&sta, now_ms())) {
        return false;
    }
    return tx_dma_start(ESP32_WMAC, &tx, queue, frame, &sta.ht, attempt, esp_random());
}

static void update_rate(unsigned attempt, bool acked)
{
    uint8_t current = data_rates.rate[0] & 7;
    uint8_t next = tx_feedback(&feedback, sta.ht.mcs, current, attempt, acked);
    if (next != current) {
        data_rates = tx_link_rates(&sta.ht, next, tx_select_rates(sta.supported_rates, sta.rate));
    }
}

#ifdef CONFIG_CEDARMAC_TX_AMPDU
static void finish_aggregate(tx_result_t result, uint32_t info, uint32_t low, uint32_t high)
{
    if (data_epoch != sta.tx_epoch || !link_up) {
        result = TX_FAILED;
    }
    unsigned acked = tx_ampdu_complete(&aggregate, result, info, low, high);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    if (data_epoch == sta.tx_epoch && link_up) {
        link_tx(&idf.quality, data_frame.rate, sta.ht.secondary, aggregate.repeated,
                acked, result == TX_FAILED ? aggregate.count : 0, esp_timer_get_time());
    }
#endif
    if (result == TX_FAILED) {
        tx_failed += aggregate.count;
        return;
    }
    if (sta.tx_ba[aggregate.tid].state == BA_ACTIVE) {
        sta.tx_ba[aggregate.tid].misses = aggregate.misses;
    }
    ht_acked += acked;
    ht_missed += aggregate.count - acked;
    if (acked) {
        if (aggregate.acked == acked) {
            ESP_LOGI(CLIENT_TAG, "TX A-MPDU Block ACK received for %u of %u members",
                     acked, aggregate.count);
        }
        ht_tx_mcs |= 1u << (data_frame.rate & 7);
        for (unsigned i = 0; i < acked; ++i) {
            update_rate(aggregate.repeated, true);
        }
    } else if (aggregate.misses == TX_AMPDU_SLOW_DOWN) {
        // A brief run of lost Block ACKs is common at the top MCS.
        // Try the lowest supported MCS before closing the agreement.
        feedback = (tx_feedback_t){0};
        data_rates = tx_link_rates(&sta.ht, 0, tx_select_rates(sta.supported_rates, sta.rate));
    }
}
#endif

#ifdef CONFIG_CEDARMAC_IBSS
static void finish_ibss(ibss_t *s, tx_queue_t queue, uint32_t pmd, bool failed)
{
    bool control = queue == TXQ_CTRL;
    tx_result_t result = ibss_tx_complete(s, control ? control_frame.payload : data_frame.payload,
                                          control ? control_epoch : data_epoch,
                                          control ? 0 : data_attempt, pmd, failed);
    if (result == TX_RETRY) {
        if (start_tx(TXQ_DATA, &data_frame, ++data_attempt)) {
            ++tx_retries;
            return;
        }
        ++s->status.unicast_failed;
    }
    tx_failed += result != TX_ACKED;
}
#endif

// A completion only means DMA finished. Read the per-queue status before
// clearing it to tell a received ACK from a timeout.
static void finish_tx(void)
{
    tx_events_t events = tx_dma_events(ESP32_WMAC);
    if (!events.done && !events.errors) {
        return;
    }
    if (events.done) {
        power_checks += esp32_radio_tx_complete();
    }
    for (tx_queue_t queue = TXQ_CTRL; queue <= TXQ_DATA; ++queue) {
        tx_completion_t status;
        if (!tx_dma_finish(ESP32_WMAC, &tx, queue, events, &status)) {
            continue;
        }
        tx_collisions += status.collision;
        tx_timeouts += status.timeout;
        bool failed = status.collision || status.timeout;
#ifdef CONFIG_CEDARMAC_IBSS
        if (idf.ibss) {
            finish_ibss(idf.ibss, queue, status.pmd, failed);
            continue;
        }
#endif
        if (queue == TXQ_CTRL) {
            tx_result_t result = tx_result(status.pmd, failed, control_attempt, TX_RETRY_LIMIT,
                                           control_epoch, sta.tx_epoch);
            // Keep initial key replies ahead of DHCP. Null Data also
            // needs confirmation before the next power transition.
            bool retry = initial_key_reply || sta_roam_null(&sta) || sta.btm.phase == BTM_ACK;
#ifdef CONFIG_CEDARMAC_IDF_API
            // After waking for disconnect, a lost disassociation can
            // leave the AP buffering traffic for a departed station.
            retry |= idf_visit_null() || control_frame.payload[0] == FC_DISASSOC;
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
            retry |= null_pending;
#endif
            if (retry && result == TX_RETRY &&
                start_tx(TXQ_CTRL, &control_frame, ++control_attempt)) {
                ++tx_retries;
                key_retries += initial_key_reply;
                continue;
            }
            if (sta_roam_null(&sta)) {
                sta_roam_ack(&sta, result == TX_ACKED && control_epoch == sta.tx_epoch, now_ms());
            }
#ifdef CONFIG_CEDARMAC_IDF_API
            if (idf_visit_null()) {
                idf_visit_ack(result == TX_ACKED && control_epoch == sta.tx_epoch);
            }
#endif
            if (sta.btm.phase == BTM_ACK) {
                sta_btm_ack(&sta, result == TX_ACKED && control_epoch == sta.tx_epoch);
            }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
            if (null_pending) {
                null_pending = false;
                ps_complete(&ps, result == TX_ACKED && control_epoch == sta.tx_epoch,
                            esp_timer_get_time());
            }
#endif
            tx_failed += result != TX_ACKED;
            continue;
        }
        unsigned retry_limit = tx_sta_retry_limit(data_rates);
        tx_result_t result = tx_result(status.pmd, failed, data_attempt, retry_limit,
                                       data_epoch, sta.tx_epoch);
#ifdef CONFIG_CEDARMAC_TX_AMPDU
        if (aggregate.in_flight) {
            finish_aggregate(result, status.ba_info, status.ba_low, status.ba_high);
            continue;
        }
#endif
        if (data_frame.rate >= TX_HT && data_epoch == sta.tx_epoch) {
            if (result == TX_ACKED) {
                ht_tx_mcs |= 1u << (data_frame.rate & 7);
#ifdef CONFIG_CEDARMAC_TX_AMPDU
                if (data_frame.payload[0] == FC_QOS_DATA) {
                    uint8_t tid = data_frame.payload[data_address_end(data_frame.payload)] & 15;
                    if (tid < STA_TX_TIDS) {
                        eligible_tids |= 1u << tid;
                    }
                }
#endif
                if (!ht_acked++) {
                    ESP_LOGI(CLIENT_TAG, "HT TX acknowledged MCS%u, %u MHz, %s GI",
                             data_frame.rate & 7, tuned_secondary ? 40 : 20,
                             (data_frame.rate & 8) ? "short" : "long");
                }
            } else {
                ++ht_missed;
            }
        }
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
        unsigned completed_attempt = data_attempt;
#endif
        if (result == TX_RETRY && link_up && sta.phase == STA_ASSOCIATED) {
            // Reuse the same DMA buffer. Re-encapsulating would allocate
            // another sequence number and advance the CCMP/TKIP counter.
            ++data_attempt;
            data_frame.rate = tx_sta_attempt_rate(data_rates, data_attempt, data_frame.len);
            if (start_tx(TXQ_DATA, &data_frame, data_attempt)) {
                ++tx_retries;
                continue;
            }
        }
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
        if (data_epoch == sta.tx_epoch && link_up) {
            link_tx(&idf.quality, data_frame.rate, sta.ht.secondary, completed_attempt,
                    result == TX_ACKED, result != TX_ACKED, esp_timer_get_time());
        }
#endif
        if (result != TX_ACKED) {
            ++tx_failed;
        }
        if (data_epoch == sta.tx_epoch && link_up && sta.ht.mcs &&
            (result == TX_ACKED || data_attempt == retry_limit)) {
            update_rate(data_attempt, result == TX_ACKED);
        }
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        if (sta.tx_fragment) {
            if (result == TX_ACKED && link_up && sta.phase == STA_ASSOCIATED &&
                data_epoch == sta.tx_epoch) {
                data_frame.len = sta_next_fragment(&sta, data_frame.payload);
                data_frame.rate = data_rates.rate[0];
                data_attempt = 0;
                if (data_frame.len && start_tx(TXQ_DATA, &data_frame, 0)) {
                    ++tx_frames;
                    continue;
                }
                ++tx_failed;
            }
            fragment_tx_clear(&sta.tx_fragment);
        }
#endif
    }
}

// Management, EAPOL and power management use a separate slot at a basic rate.
static bool submit_control(size_t len)
{
    uint8_t rate = sta.rate;
#ifdef CONFIG_CEDARMAC_IDF_API
    // Explicit scans can run before the first station profile is bound.
    if (len && control_buf[0] == FC_PROBE_REQ && idf.disable_11b[WIFI_IF_STA]) {
        rate = TX_OFDM_6;
    }
    // Only the first submission appends elements. A retry reuses the buffer.
    len = idf_vendor_append(control_buf, len, STA_MAX_TX);
#endif
    initial_key_reply = sta.phase == STA_SECURING && tx_clear_key_reply(control_buf, len);
    control_epoch = sta.tx_epoch;
    control_attempt = 0;
    control_frame = (tx_frame_t){.payload = control_buf, .len = len, .rate = rate};
    if (!len || !start_tx(TXQ_CTRL, &control_frame, 0)) {
        return false;
    }
    ++tx_frames;
    return true;
}

static bool submit_protocol(const uint8_t *frame, size_t len)
{
    finish_tx();
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    ps_activity(&ps, esp_timer_get_time());
#endif
    if (tx.busy[TXQ_CTRL] || len > STA_MAX_TX) {
        return false;
    }
    memcpy(control_buf, frame, len);
    bool sent = submit_control(len);
    if (sent && len && frame[0] == FC_PROBE_REQ && sta.phase == STA_SCANNING) {
        ++scan_probes;
    }
    if (sent && frame == sta.key_reply.frame) {
        ESP_LOGI(CLIENT_TAG, "Submitted deferred initial key reply");
    }
    return sent;
}

static bool next_data(tx_frame_t *frame, uint8_t *buf, int tid)
{
    net_packet_t *packet;
    while ((packet = net_port_take_data(&port, sta.ht.mcs ? sta.ht.edca : NULL, tid))) {
        size_t len = 0;
#ifdef CONFIG_CEDARMAC_TX_AMSDU
        // The worker owns the staged FIFOs. Check the next eligible
        // packet before consuming it. Never nest A-MSDU inside A-MPDU.
        net_packet_t *second = tid < 0 ? traffic_peek(&port.traffic) : NULL;
        if (second) {
            len = sta_amsdu_pair(&sta, packet->bytes, packet->length,
                                 second->bytes, second->length, buf + TX_PREFIX);
            if (len) {
                net_port_consume_staged(&port);
            }
        }
#endif
        if (!len) {
            len = sta_encapsulate(&sta, packet->bytes, packet->length, buf + TX_PREFIX);
        }
        free(packet);
        if (len) {
            *frame = (tx_frame_t){
                .payload = buf + TX_PREFIX, .len = len,
                .rate = data_rates.rate[0],
            };
            return true;
        }
    }
    return false;
}

#ifdef CONFIG_CEDARMAC_TX_AMPDU
static bool start_aggregate(bool retry)
{
    if (!tx_dma_aggregate(ESP32_WMAC, &tx, data_tail, members, aggregate.count,
                          &sta.ht, retry, esp_random())) {
        return false;
    }
    sta.tx_ba[aggregate.tid].last_ms = now_ms();
    aggregate.in_flight = true;
    aggregate.repeated = retry;
    aggregate.retry_mask = 0;
    ++aggregate.sent;
    aggregate.members += aggregate.count;
    data_attempt = retry;
    data_frame = members[0];
    return true;
}

static bool send_aggregate(uint8_t tid)
{
    // Never wait for another packet. Reserve enough space for an MTU
    // before taking the next entry, since it may be larger than the last.
    tx_packing_t packing = {0};
    unsigned count = 1;
    members[0] = data_frame;
    while (count < sta.tx_ba[tid].window && count < TX_BA_LIMIT &&
           tx_dma_room(&packing, &members[count - 1], &sta.ht, sizeof(data_buf), STA_MAX_TX) &&
           next_data(&members[count], data_buf + packing.used, tid)) {
        ++count;
    }
    if (count == 1) {
        return false;
    }
    aggregate.count = count;
    aggregate.first_seq = tx.seq.qos[tid];
    aggregate.tid = tid;
    aggregate.misses = sta.tx_ba[tid].misses;
    if (start_aggregate(false)) {
        tx_frames += count;
    } else {
        tx_failed += count;
    }
    return true;
}

static bool recover_aggregate(void)
{
    // Drain holes in sequence order before allocating any new CCMP PN.
    // Retry the original MPDU and discard stale copies after a key change.
    tx_ba_t *ba = &sta.tx_ba[aggregate.tid];
    if (aggregate.retry_mask && ba->state == BA_ACTIVE) {
        uint8_t rate = tx_ampdu_repeat_rate(&aggregate, data_rates, ba->window,
                                            data_epoch, sta.tx_epoch);
        if (rate) {
            for (unsigned i = 0; i < aggregate.count; ++i) {
                members[i].rate = rate;
            }
            if (start_aggregate(true)) {
                tx_retries += aggregate.count;
                return true;
            }
        }
    }
    unsigned member;
    while ((member = tx_ampdu_retry(&aggregate, data_epoch, sta.tx_epoch))) {
        data_frame = members[member - 1];
        data_attempt = aggregate.repeated ? 2 : 1;
        data_frame.rate = tx_sta_attempt_rate(data_rates, data_attempt, data_frame.len);
        if (start_tx(TXQ_DATA, &data_frame, data_attempt)) {
            ++tx_retries;
            return true;
        }
        ++tx_failed;
    }
    return false;
}
#endif

// Schedule before encryption so priority changes preserve packet number
// order. Complete any retries before starting another batch.
static void queue_data(void)
{
    if (tx.busy[TXQ_DATA] || tx.busy[TXQ_CTRL]) {
        return;
    }
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    if (recover_aggregate() || sta_tx_ba_waiting(&sta)) {
        return;
    }
    tx_ba_t *last = &sta.tx_ba[aggregate.tid];
    if (last->misses >= TX_AMPDU_STOP && last->state == BA_ACTIVE) {
        ESP_LOGW(CLIENT_TAG, "TX Block ACK missing on TID %u, reverting to individual frames", aggregate.tid);
        sta_stop_tx_ba(&sta, aggregate.tid);
        return;
    }
    // Negotiate during an idle gap. A lost response should not leave a
    // burst of already queued packets waiting behind the ADDBA timer.
    if (eligible_tids && !net_port_pending(&port)) {
        for (unsigned tid = 0; tid < STA_TX_TIDS; ++tid) {
            if ((eligible_tids & (1u << tid)) && sta.tx_ba[tid].state == BA_IDLE &&
                sta_start_tx_ba(&sta, tid, tx.seq.qos[tid], now_ms())) {
                ESP_LOGI(CLIENT_TAG, "TX Block ACK requested for TID %u", tid);
                return;
            }
        }
    }
#endif
    if (next_data(&data_frame, data_buf, -1)) {
        data_epoch = sta.tx_epoch;
        data_attempt = 0;
#ifdef CONFIG_CEDARMAC_TX_AMPDU
        if (data_frame.payload[0] == FC_QOS_DATA) {
            uint8_t tid = data_frame.payload[data_address_end(data_frame.payload)] & 0x8f;
            if (tid < STA_TX_TIDS && sta.tx_ba[tid].state == BA_ACTIVE && send_aggregate(tid)) {
                return;
            }
        }
#endif
        if (start_tx(TXQ_DATA, &data_frame, 0)) {
            ++tx_frames;
#ifdef CONFIG_CEDARMAC_TX_AMSDU
            if (data_frame.payload[0] == FC_QOS_DATA &&
                (data_frame.payload[data_address_end(data_frame.payload)] & 0x80)) {
                ++tx_amsdu;
            }
#endif
        } else {
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
            fragment_tx_clear(&sta.tx_fragment);
#endif
            ++tx_failed;
        }
    }
}

#if defined(CONFIG_CEDARMAC_BENCHMARK) || defined(CONFIG_CEDARMAC_IDF_API)
typedef struct {
    unsigned active, size, delayed, duplicate, skipped, no_memory;
    unsigned skipped_bar, skipped_timeout;
} rx_summary_t;

static rx_summary_t rx_summary(void)
{
    rx_summary_t total = {.no_memory = sta.ethernet_nomem};
    for (unsigned slot = 0; slot < STA_RX_AGREEMENTS; ++slot) {
        const rx_ba_t *ba = &sta.ba[slot];
        const rx_window_t *w = &ba->window;
        if (w->size) {
            total.active |= 1u << ba->tid;
            if (w->size > total.size) {
                total.size = w->size;
            }
        }
        total.delayed += w->delayed;
        total.duplicate += w->duplicate;
        total.skipped += w->skipped;
        total.no_memory += w->no_memory;
        total.skipped_bar += w->skipped_bar;
        total.skipped_timeout += w->skipped_timeout;
    }
    return total;
}
#endif

#ifdef CONFIG_CEDARMAC_BENCHMARK
// A periodic report takes about 37 ms on the 115200 baud console. Copy
// values once on the radio task and let the lower priority event loop
// print them. No callback can follow pointers into the live reorder queue.
static ESP_EVENT_DEFINE_BASE(CEDARMAC_REPORT);
typedef struct {
    int noise;
    unsigned checks, power, rate;
    unsigned frames, retries, failed, collisions, timeouts, drops, waits, key_retries;
    bool ht;
    unsigned acked, missed, rx, rx_mcs, tx_mcs;
    unsigned ampdu, amsdu, window, delayed, duplicate, skipped, no_memory;
    unsigned chains, invalid, netif_drops;
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    tx_ampdu_t aggregate;
#endif
} radio_report_t;

static void print_report(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const radio_report_t *r = data;
    ESP_LOGI(CLIENT_TAG, "PHY noise %d dBm, noise checks %u, power checks %u, "
             "data rate %u.%u Mbps, TX %u, retries %u, unconfirmed %u, "
             "collisions %u, queue timeouts %u, handoff drops %u, waits %u, key retries %u",
             r->noise, r->checks, r->power, r->rate / 10, r->rate % 10,
             r->frames, r->retries, r->failed, r->collisions, r->timeouts,
             r->drops, r->waits, r->key_retries);
    if (!r->ht) {
        return;
    }
    ESP_LOGI(CLIENT_TAG, "HT TX ACK %u, missed %u, HT RX data %u, RX MCS mask 0x%02x, "
             "TX MCS mask 0x%02x", r->acked, r->missed, r->rx, r->rx_mcs, r->tx_mcs);
    ESP_LOGI(CLIENT_TAG, "RX A-MPDU members %u, A-MSDUs %u, BA window %u, "
             "delayed %u, duplicate %u, skipped %u, no memory %u, chains %u, invalid %u, "
             "netif drops %u", r->ampdu, r->amsdu, r->window, r->delayed, r->duplicate,
             r->skipped, r->no_memory, r->chains, r->invalid, r->netif_drops);
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    ESP_LOGI(CLIENT_TAG, "TX A-MPDU bursts %u, members %u, acknowledged %u, partial %u, missed %u",
             r->aggregate.sent, r->aggregate.members, r->aggregate.acked,
             r->aggregate.partial, r->aggregate.missed);
#endif
}
#endif

static int measure_noise(int64_t now)
{
    int dbm;
    esp32_radio_check_noise(&dbm);
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    idf.noise_time_us = now;
    idf.noise_floor_dbm = dbm;
#else
    (void)now;
#endif
    return dbm;
}

static void maintain_phy(void)
{
    int64_t now = esp_timer_get_time();
    if (now < next_noise_us) {
        return;
    }
    int noise_dbm = measure_noise(now);
    next_noise_us += noise_us;
    if (next_noise_us <= now) {
        next_noise_us = now + noise_us;
    }
#ifdef CONFIG_CEDARMAC_BENCHMARK
    static int64_t next_stats;
    static unsigned noise_checks;
    ++noise_checks;
    if (now >= next_stats) {
        rx_summary_t w = rx_summary();
        radio_report_t report = {
            .noise = noise_dbm, .checks = noise_checks, .power = power_checks,
            .rate = tx_tenths_mbps(data_rates.rate[0], tuned_secondary != 0),
            .frames = tx_frames, .retries = tx_retries, .failed = tx_failed,
            .collisions = tx_collisions, .timeouts = tx_timeouts, .key_retries = key_retries,
            .drops = atomic_load_explicit(&port.drops, memory_order_relaxed),
            .waits = atomic_load_explicit(&port.waits, memory_order_relaxed),
            .ht = sta.ht.mcs != 0, .acked = ht_acked, .missed = ht_missed, .rx = ht_rx,
            .rx_mcs = ht_rx_mcs, .tx_mcs = ht_tx_mcs, .ampdu = rx_ampdu, .amsdu = rx_amsdu,
            .window = w.size, .delayed = w.delayed, .duplicate = w.duplicate,
            .skipped = w.skipped, .no_memory = w.no_memory, .chains = rx_chains,
            .invalid = rx_invalid, .netif_drops = rx_netif_drops,
#ifdef CONFIG_CEDARMAC_TX_AMPDU
            .aggregate = aggregate,
#endif
        };
        // Skip this snapshot if the event loop is full.
        (void)esp_event_post(CEDARMAC_REPORT, 0, &report, sizeof(report), 0);
        next_stats = now + 10000000;
    }
#else
    (void)noise_dbm;
#endif
}

static void resume_scan(void)
{
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_sync(0, 0, 0);
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    atomic_store(&has_ip, false);
    ps = (power_save_t){0};
    sleep_until = 0;
    null_pending = false;
#endif
    if (link_up) {
        link_up = false;
        net_port_action(&port, esp_netif_action_disconnected);
        net_port_flush(&port);
    }
    wmac_filter(ESP32_WMAC, sta.mac, NULL);
    next_scan_log = 0;
    scan_started_ms = now_ms();
    scan_probes = 0;
}

static esp_err_t tune_channel(uint8_t channel, uint8_t secondary)
{
    if (tuned_channel != channel || tuned_secondary != secondary) {
#ifdef CONFIG_CEDARMAC_IDF_API
        idf_carrier_reset();
#endif
        esp_err_t err = esp32_radio_tune(channel, secondary);
        if (err != ESP_OK) {
            return err;
        }
        tuned_secondary = secondary;
        tuned_channel = channel;
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
        idf.noise_time_us = 0;
#endif
    }
    return ESP_OK;
}

static bool roam_tune(uint8_t channel, bool visiting)
{
    if (tune_channel(channel, visiting ? 0 : sta.ht.secondary) != ESP_OK) {
        return false;
    }
    wmac_filter(ESP32_WMAC, sta.mac, visiting ? NULL : sta.bssid);
#ifdef CONFIG_CEDARMAC_IDF_API
    idf.current = channel;
#endif
    return true;
}

static void roam_selected(const uint8_t *frame, size_t len, int8_t rssi)
{
    scan_started_ms = now_ms();
    scan_probes = 0;
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    aggregate = (tx_ampdu_t){0};
    eligible_tids = 0;
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    idf_reassociating(&sta, frame, len, rssi);
#endif
    ESP_LOGI(CLIENT_TAG, "Reassociating on channel %u, RSSI %d", sta.channel, rssi);
}

static bool tune(uint8_t secondary)
{
    esp_err_t err = tune_channel(sta.channel, secondary);
#ifdef CONFIG_CEDARMAC_IDF_API
    if (err != ESP_OK) {
        idf_disconnected(WIFI_REASON_CONNECTION_FAIL);
        return false;
    }
    idf.current = sta.channel;
#else
    ESP_ERROR_CHECK(err);
#endif
    return true;
}

static void handle_event(sta_event_t event)
{
    if (event == STA_SWITCH_CHANNEL) {
        if (tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) {
            return;
        }
#ifdef CONFIG_CEDARMAC_ESPNOW
        if (!now_radio_idle()) {
            return;
        }
#endif
        uint8_t previous = sta.channel;
        bool tuned = tune_channel(sta.csa.target, 0) == ESP_OK;
        event = sta_switched(&sta, tuned, now_ms());
        if (tuned) {
#ifdef CONFIG_CEDARMAC_ESPNOW
            now_sync(0, 0, 0);
#endif
            data_rates = tx_select_rates(sta.supported_rates, sta.rate);
            if (sta.ht.mcs) {
                data_rates = tx_link_rates(&sta.ht, 3, data_rates);
            }
            feedback = (tx_feedback_t){0};
#ifdef CONFIG_CEDARMAC_IDF_API
            idf_switched(&sta);
#endif
            ESP_LOGI(CLIENT_TAG, "Channel switch %u to %u, waiting for beacon", previous, sta.channel);
        }
    }
    switch (event) {
    case STA_TUNE:
        if (!tune(0)) {
            break;
        }
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_scan(sta.channel);
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
        bool active = sta_probe(&sta, now_ms());
        idf_join_dwell(&sta, now_ms(), active);
#else
        sta_probe(&sta, now_ms());
#endif
#ifdef CONFIG_CEDARMAC_DISCONNECTED_SLEEP
        if (scan_wait_start_us) {
            ESP_LOGI(CLIENT_TAG, "Scan wait, backoff %u ms, elapsed %" PRId64 " us, PHY off %" PRId64 " us",
                     sta.scan_backoff_ms, esp_timer_get_time() - scan_wait_start_us, scan_off_us);
            scan_wait_start_us = scan_off_us = 0;
        }
#endif
        if (now_ms() >= next_scan_log) {
            ESP_LOGI(CLIENT_TAG, "Listening for %s on channel %u, %s scan, probes %u, RX %u, beacons %u",
                     NETWORK_MODE, sta.channel, sta.scan_mode == STA_SCAN_DIRECTED ? "directed" :
                     sta.scan_mode == STA_SCAN_ACTIVE ? "wildcard" : "passive",
                     scan_probes, rx_frames, rx_beacons);
            next_scan_log = now_ms() + 10000;
        }
        break;
    case STA_PROTECTED:
        if (now_ms() >= next_protected_log) {
            ESP_LOGW(CLIENT_TAG, "Ignoring protected AP, this client needs an open network");
            next_protected_log = now_ms() + 10000;
        }
        break;
    case STA_INCOMPATIBLE:
        if (now_ms() >= next_protected_log) {
            ESP_LOGW(CLIENT_TAG, "Ignoring incompatible AP, check security and rates");
            next_protected_log = now_ms() + 10000;
        }
        break;
    case STA_FOUND:
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_join(sta.channel);
#endif
        wmac_filter(ESP32_WMAC, sta.mac, sta.bssid);
        ESP_LOGI(CLIENT_TAG, "Found AP on channel %u via %s, probes %u, scan %" PRId64
                 " ms, beacons %u",
                 sta.channel, sta.joined_by_probe ? "probe response" : "beacon",
                 scan_probes, now_ms() - scan_started_ms, rx_beacons);
        ESP_LOGI(CLIENT_TAG, "Requesting %s", sta.ht.secondary ? "HT40 + WMM" :
                 sta.ht.mcs ? "HT20 + WMM" : "legacy b/g");
        break;
    case STA_SEND_REQUEST:
        ESP_LOGI(CLIENT_TAG, "%s attempt %u",
                 sta.phase == STA_AUTHENTICATING ? "Authentication" : "Association", sta.attempts);
        if (tx.busy[TXQ_CTRL] || !submit_control(sta_request(&sta, control_buf))) {
            ESP_LOGW(CLIENT_TAG, "Management queue busy, request deferred");
        }
        break;
    case STA_HANDSHAKE:
        if (!tune(sta.ht.secondary)) {
            break;
        }
        ESP_LOGI(CLIENT_TAG, "%s handshake, pairwise %s, group %s", NETWORK_MODE,
                 personal_cipher(sta.security, false), personal_cipher(sta.security, true));
        break;
    case STA_RETRY_JOIN:
        resume_scan();
        break;
    case STA_KEY_FAILED:
        ESP_LOGW(CLIENT_TAG, "Key negotiation failed or timed out. RX %u, TX %u, failed %u",
                 rx_frames, tx_frames, tx_failed);
#ifdef CONFIG_CEDARMAC_IDF_API
        idf_disconnected(WIFI_REASON_HANDSHAKE_TIMEOUT);
#else
        resume_scan();
#endif
        break;
    case STA_CONNECTED:
        if (!tune(sta.ht.secondary)) {
            break;
        }
#ifdef CONFIG_CEDARMAC_APSTA
        ESP_ERROR_CHECK(sta_share_channel(&sta, sta.channel) ? ESP_OK : ESP_ERR_INVALID_STATE);
        ESP_ERROR_CHECK(softap_radio_start(sta.channel));
#endif
        if (sta.security) {
            ESP_LOGI(CLIENT_TAG, "%s keys installed", NETWORK_MODE);
            if (personal_uses_ft(sta.security)) {
                ESP_LOGI(CLIENT_TAG, "%s %s", personal_uses_sae(sta.security) ? "FT-SAE" : "FT-PSK",
                         sta.fast_transition ? "handoff" : "initial association");
            }
        }
        ESP_LOGI(CLIENT_TAG, "%s", link_up ? "Reassociated, keeping network interface up" :
                                             "Associated, requesting DHCP");
        data_rates = tx_select_rates(sta.supported_rates, sta.rate);
        ht_acked = ht_missed = ht_rx = ht_rx_mcs = ht_tx_mcs = 0;
        feedback = (tx_feedback_t){0};
#ifdef CONFIG_CEDARMAC_TX_AMPDU
        memset(&aggregate, 0, sizeof(aggregate));
        eligible_tids = 0;
#endif
        rx_ampdu = rx_amsdu = rx_netif_drops = 0;
        received_tids = 0;
#ifdef CONFIG_CEDARMAC_TX_AMSDU
        tx_amsdu = 0;
#endif
#ifndef CONFIG_CEDARMAC_IDF_API
        rx_chains = rx_invalid = 0;
#endif
        if (sta.ht.mcs) {
            data_rates = tx_link_rates(&sta.ht, 3, data_rates);
            wmm_edca_t be = sta.ht.edca[WMM_BEST_EFFORT];
            ESP_LOGI(CLIENT_TAG, "HT%u negotiated, AP MCS mask 0x%02x, WMM BE AIFSN %u CW %u-%u",
                     sta.ht.secondary ? 40 : 20, sta.ht.mcs, be.aifsn, be.cw_min, be.cw_max);
        }
        noise_us = noise_period_us(sta.beacon_interval_tu);
        next_noise_us = esp_timer_get_time() + noise_us;
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
        ps = (power_save_t){0};
        ps_since = esp_timer_get_time();
        next_ps_log = ps_since + 5000000;
        cycles = local_wakes = dtim_period = 0;
        off_us = longest_us = 0;
        ESP_LOGI(CLIENT_TAG, "Modem sleep %s, beacon interval %u TU, listen interval %u",
                 policy_name(effective_policy()),
                 sta.beacon_interval_tu, sta.listen_interval);
#endif
        bool moved = link_up;
        link_up = true;
#ifdef CONFIG_CEDARMAC_IDF_API
        idf_connected(&sta);
        if (!idf.connected) {
            break;
        }
        next_dhcp_check = now_ms() + 500;
#else
        next_dhcp_check = now_ms() + 15000;
#endif
        if (!moved) {
            net_port_action(&port, esp_netif_action_connected);
        }
        break;
    case STA_REJECTED:
    case STA_DISCONNECTED:
    case STA_NO_RESPONSE:
#ifdef CONFIG_CEDARMAC_IDF_API
        idf_disconnected(event == STA_REJECTED ? WIFI_REASON_ASSOC_FAIL :
                         event == STA_NO_RESPONSE ? WIFI_REASON_CONNECTION_FAIL :
                         sta.reason ? sta.reason : WIFI_REASON_BEACON_TIMEOUT);
#else
        ESP_LOGW(CLIENT_TAG, "%s (code %u), resuming scan. TX %u, failed %u",
                 event == STA_REJECTED ? "AP rejected request" :
                 event == STA_NO_RESPONSE ? "No reply" : "Link lost", sta.reason,
                 tx_frames, tx_failed);
        resume_scan();
#endif
        break;
    default:
        break;
    }
}

static void deliver(sta_ethernet_t eth)
{
    if (net_port_input(&port, eth.bytes, eth.len)) {
        ++rx_delivered;
    } else {
        ++rx_netif_drops;
    }
}

#ifdef CONFIG_CEDARMAC_AIRKISS
static void deliver_airkiss(sta_ethernet_t eth)
{
    sc_airkiss_reply_to(eth.bytes, eth.len, sta.bssid);
    deliver(eth);
}

// Keep ordinary station delivery unchanged outside AirKiss confirmation.
void idf_radio_airkiss_listen(bool enable)
{
    if (sta.deliver == deliver_airkiss || sta.deliver == deliver) {
        sta.deliver = enable ? deliver_airkiss : deliver;
    }
}
#endif

static void observe_data(const uint8_t *payload, rx_phy_t phy)
{
#ifdef CONFIG_CEDARMAC_UAPSD
    bool served = false;
    if (!(payload[RA] & 1) && (payload[0] == FC_QOS_DATA || payload[0] == FC_QOS_NULL)) {
        uint8_t qos = payload[data_address_end(payload)];
        served = ps_delivery(&ps, wmm_uapsd_bit(qos & 15), qos & WMM_EOSP,
                             payload[1] & MORE_DATA, payload[0] == FC_QOS_NULL, esp_timer_get_time());
        if (payload[0] == FC_QOS_NULL) {
            return;
        }
    }
#endif
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
    if (!(payload[4] & 1)) {
        link_rx(&idf.quality, phy, esp_timer_get_time());
    }
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (payload[4] & 1) {
        ps_group(&ps, esp_timer_get_time());
#ifdef CONFIG_CEDARMAC_UAPSD
    } else if (!served) {
#else
    } else {
#endif
        ps_activity(&ps, esp_timer_get_time());
    }
#endif
    if (payload[0] == 0x88 && (payload[data_address_end(payload)] & 0x80)) {
        ++rx_amsdu;
    }
    if (sta.ht.mcs && phy.ht && phy.mcs < 8 && !(payload[4] & 1)) {
        if (phy.aggregate) {
            if (payload[0] == FC_QOS_DATA) {
                received_tids |= 1u << (payload[data_address_end(payload)] & 15);
            }
            if (!rx_ampdu++) {
                ESP_LOGI(CLIENT_TAG, "RX A-MPDU member delivered at MCS%u", phy.mcs);
            }
        }
        ht_rx_mcs |= 1u << phy.mcs;
        if (!ht_rx++) {
            ESP_LOGI(CLIENT_TAG, "HT RX delivered MCS%u, %u MHz, %s GI",
                     phy.mcs, phy.wide ? 40 : 20, phy.short_gi ? "short" : "long");
        }
    }
}

#ifdef CONFIG_CEDARMAC_IBSS
static void ibss_link(const ibss_t *s)
{
    if (link_up == s->status.active) {
        return;
    }
    link_up = s->status.active;
    wmac_filter(ESP32_WMAC, s->mac, link_up ? s->status.bssid : NULL);
    if (link_up) {
        net_port_flush(&port);
        net_port_action(&port, esp_netif_action_connected);
    } else {
        net_port_action(&port, esp_netif_action_disconnected);
        net_port_flush(&port);
    }
}
#endif

static void receive_mpdu(rx_phy_t phy, const uint8_t *payload,
                         size_t len, size_t stripped)
{
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss) {
        if (phy.interfaces & 1 && !stripped && !phy.aggregate) {
            ++rx_frames;
            sta_ethernet_t eth = ibss_receive(idf.ibss, payload, len, esp_timer_get_time());
            ibss_link(idf.ibss);
            if (eth.bytes) {
                deliver(eth);
            }
        }
        return;
    }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    // Only the independent receive services follow a temporary retune.
    if (idf_visit_paused() && idf.current != idf.home) {
        return;
    }
    // A wildcard probe can be received on both interfaces. Report it once.
    if (!stripped && len >= HEADER + STA_FCS && !(payload[0] & 0x0c)) {
        idf_vendor_receive(payload, len - STA_FCS, phy.interfaces, phy.rssi);
    }
#endif
#ifdef WITH_SOFTAP
    // Wildcard probes can match only the first receiver even when both
    // BSSIDs are active. The AP validates the addresses and SSID itself.
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (idf_dual_ap()) {
        if ((phy.interfaces & 3) || payload[0] == FC_PROBE_REQ) {
            softap_radio_receive(phy, payload, len, stripped);
        }
        return;
    }
#endif
    if ((phy.interfaces & 2) || payload[0] == FC_PROBE_REQ) {
        softap_radio_receive(phy, payload, len, stripped);
    }
    if (!(phy.interfaces & 1)) {
        return;
    }
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    if (len < STA_FCS || !idf_receive(&sta, payload, len - STA_FCS, phy.rssi)) {
        return;
    }
#endif
    ++rx_frames;
    if (payload[1] & 0x40) {
        ++rx_protected;
    }
    if (len >= 36 + STA_FCS && payload[0] == 0x80) {
        ++rx_beacons;
        if (rx_beacons == 1 && sta.joined_by_probe) {
            ESP_LOGI(CLIENT_TAG, "First beacon after probe response");
        }
    }
    uint8_t windows[STA_RX_AGREEMENTS];
    for (unsigned i = 0; i < STA_RX_AGREEMENTS; ++i) {
        windows[i] = sta.ba[i].window.size;
    }
    unsigned active = sta_tx_ba_active(&sta);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    uint32_t epoch = sta.tx_epoch;
#endif
    sta_event_t event = sta_receive_hw(&sta, payload, len, now_ms(), stripped, phy);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (epoch != sta.tx_epoch) {
        ps_activity(&ps, esp_timer_get_time());
    }
#endif
    for (unsigned i = 0; i < STA_RX_AGREEMENTS; ++i) {
        if (windows[i] != sta.ba[i].window.size) {
            ESP_LOGI(CLIENT_TAG, "RX Block ACK TID %u, window %u", sta.ba[i].tid, sta.ba[i].window.size);
        }
    }
    unsigned changed = active ^ sta_tx_ba_active(&sta);
    while (changed) {
        unsigned tid = __builtin_ctz(changed);
        ESP_LOGI(CLIENT_TAG, "TX Block ACK TID %u, window %u, spacing code %u",
                 tid, sta.tx_ba[tid].window, sta.ht.ampdu_params >> 2);
        changed &= changed - 1;
    }
    if (event != STA_IDLE && event != STA_DATA) {
        handle_event(event);
    }
}

#ifdef CONFIG_CEDARMAC_RX_INFO
static void notify_radio(void)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    TaskHandle_t task = atomic_load(&radio_worker);
    if (task) {
        xTaskNotify(task, 0, eNoAction);
    }
#else
    xTaskNotify(port.worker, 0, eNoAction);
#endif
}
#endif

// A burst can occupy several descriptors. Recycle the whole completion in
// order, even if the packet was malformed. Leave partial DMA writes alone.
static void drain_rx(void)
{
    unsigned drained = 0;
    while (drained < RX_POOL) {
        uint8_t *bytes;
        size_t len;
        unsigned count = rx_collect(&rx_queue, &bytes, &len);
        if (!count) {
            return;
        }
        rx_chains += count > 1;
#ifdef CONFIG_CEDARMAC_RX_INFO
        rx_services_read(&bytes, &len, tuned_channel, tuned_secondary);
#endif
        if (!rx_unpack(bytes, len, receive_mpdu)) {
            ++rx_invalid;
        }
        drained += count;
        ESP_ERROR_CHECK(esp32_radio_recycle(&rx_queue, count));
    }
    // Let TX and protocol timers run between batches, even at high RX load.
    xTaskNotify(xTaskGetCurrentTaskHandle(), 0, eNoAction);
}

#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
static ESP_EVENT_DEFINE_BASE(PS_REPORT);
typedef struct {
    int64_t elapsed_ms, off_ms, longest_us;
    unsigned cycles, buffered, local, missed, failures;
    uint8_t dtim;
    cedarmac_ps_t policy;
    uint16_t listen_interval;
} ps_report_t;

static void print_ps(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ps_report_t *r = data;
    ESP_LOGI(CLIENT_TAG, "PS status cycles %u, off %" PRId64 " ms of %" PRId64
             " ms, buffered %u, local %u, missed %u, failed %u, DTIM %u, policy %s, "
             "listen %u, longest %" PRId64 " us",
             r->cycles, r->off_ms, r->elapsed_ms, r->buffered, r->local, r->missed, r->failures,
             r->dtim, policy_name(r->policy), r->listen_interval, r->longest_us);
#ifdef CONFIG_CEDARMAC_DFS_REPORT
    // The event task can print profiler snapshots without blocking RX.
    // Reading the current clock here would only show the busy CPU.
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_pm_dump_locks(stdout));
#endif
}

#ifdef CONFIG_CEDARMAC_IDF_API
esp_event_handler_instance_t idf_power_reports_subscribe(void)
{
    esp_event_handler_instance_t handler = NULL;
    // A missing event loop must not prevent Wi-Fi initialization.
    if (esp_event_handler_instance_register(PS_REPORT, 0, print_ps, NULL, &handler) != ESP_OK) {
        return NULL;
    }
    return handler;
}

void idf_power_reports_unsubscribe(esp_event_handler_instance_t handler)
{
    esp_event_handler_instance_unregister(PS_REPORT, 0, handler);
}
#endif

// Return true while a power transition owns the control slot or the
// AP is buffering our traffic. Run after RX, TX completion and key timers.
static bool power_management(void)
{
    int64_t now = esp_timer_get_time();
    cedarmac_ps_t policy = effective_policy();
    ps_set_maximum(&ps, policy == CEDARMAC_PS_MAX_MODEM, now);
    if (now >= next_ps_log) {
        ps_report_t report = {
            .elapsed_ms = (now - ps_since) / 1000, .off_ms = off_us / 1000,
            .cycles = cycles, .buffered = ps.buffered, .local = local_wakes,
            .missed = ps.missed, .failures = ps.failures,
            .dtim = dtim_period, .policy = policy, .listen_interval = sta.listen_interval,
            .longest_us = longest_us,
        };
        // A DFS report at 115200 baud can hold the radio task for
        // over 50 ms. Let the event loop print a self-contained copy.
        (void)esp_event_post(PS_REPORT, 0, &report, sizeof(report), 0);
        next_ps_log = now + 10000000;
    }
    bool pending = net_port_pending(&port) || sta_rx_pending(&sta) ||
                   sta_tx_ba_waiting(&sta) || tx.busy[TXQ_DATA];
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    pending |= aggregate.retry_mask != 0;
#endif
    if (pending || sta.sa_query.until_ms || sta.csa.target || sta.roam.phase ||
        sta.btm.phase || sta_mbo_pending(&sta) || rrm_busy(&sta.rrm) ||
        policy == CEDARMAC_PS_NONE || !atomic_load(&has_ip) ||
        (tx.busy[TXQ_CTRL] && !null_pending)) {
        ps_activity(&ps, now);
    }
    if (tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) {
        return true;
    }
    ps_action_t action = ps_poll(&ps, now, &sleep_until);
    if (action == PS_SEND_SLEEP || action == PS_SEND_WAKE || action == PS_SEND_TRIGGER) {
#ifdef CONFIG_CEDARMAC_UAPSD
        size_t len = action == PS_SEND_TRIGGER ? sta_trigger(&sta, control_buf) :
                     sta_null_data(&sta, control_buf, action == PS_SEND_SLEEP);
#else
        size_t len = sta_null_data(&sta, control_buf, action == PS_SEND_SLEEP);
#endif
        null_pending = submit_control(len);
        if (!null_pending) {
            ps_complete(&ps, false, now);
        }
        return true;
    }
    // Permit ordinary PM=0 traffic while recovering from a missed wake ACK.
    return action == PS_DOZE || (ps.mode != PS_ACTIVE && !pending);
}

// Both sleep paths must close the same interrupt and DMA races. Return
// only time spent with the PHY disabled, excluding setup and wakeup.
static int64_t phy_wait(int64_t until, cedarmac_ps_t scheduled, uint32_t *cause)
{
    if (scheduled == CEDARMAC_PS_NONE || effective_policy() != scheduled ||
        tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA] || net_port_pending(&port)) {
        return 0;
    }
    radio_wait_t wait = {
        .timer = wake_timer, .interrupt = mac_interrupt, .head = rx_queue.head,
        // Only an acknowledged PM=1 permits buffering and CPU sleep.
        .light_sleep = link_up && sta.phase == STA_ASSOCIATED && ps.mode == PS_BUFFERED,
    };
    int64_t elapsed = radio_wait_off(&wait, until, cause);
    if (elapsed < 0) {
        if (link_up) {
            ps_activity(&ps, esp_timer_get_time());
        }
        return 0;
    }
    return elapsed;
}

static void modem_wait(uint32_t *cause)
{
    cedarmac_ps_t scheduled = ps.maximum ? CEDARMAC_PS_MAX_MODEM : CEDARMAC_PS_MIN_MODEM;
    int64_t elapsed = phy_wait(sleep_until, scheduled, cause);
    sleep_until = 0;
    if (elapsed) {
#ifdef CONFIG_CEDARMAC_BT_COEX
        idf_coex_wake();
#endif
        off_us += elapsed;
        if (elapsed > longest_us) {
            longest_us = elapsed;
        }
        ++cycles;
        local_wakes += net_port_pending(&port);
    }
}

#ifdef CONFIG_CEDARMAC_DISCONNECTED_SLEEP
static void wait_between_scans(uint32_t *cause, int64_t limit, int64_t edge)
{
    if (!scan_wait_start_us) {
        scan_wait_start_us = esp_timer_get_time();
    }
    // A packet racing link teardown belongs to the old association.
    if (net_port_pending(&port)) {
        net_port_flush(&port);
    }
    // A notification can interrupt the wait. Keep the original deadline
    // and let the task service the event before trying the remaining time.
    int64_t until = sta.deadline_ms * 1000;
    if (limit < until) {
        until = limit;
    }
    int64_t elapsed = until ? phy_wait(until, effective_policy(), cause) : 0;
    scan_off_us += elapsed;
    if (!elapsed && !*cause && now_ms() < sta.deadline_ms &&
        effective_policy() != CEDARMAC_PS_NONE) {
        // Avoid spinning on a busy MAC or a gap too short to gate the PHY.
        radio_wait_on(wake_timer, edge, 1, cause);
    }
}
#endif
#endif

static uint32_t wait_for_work(void)
{
    uint32_t cause = 0;
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_plan_t plan = now_radio_plan();
#elif defined(CONFIG_CEDARMAC_DISCONNECTED_SLEEP)
    const now_plan_t plan = {.until = INT64_MAX};
#endif
#ifdef CONFIG_CEDARMAC_DISCONNECTED_SLEEP
    if (sta.phase == STA_SCAN_WAIT) {
        wait_between_scans(&cause, plan.until, plan.edge);
        return cause;
    }
#endif
    TickType_t wait = pdMS_TO_TICKS(sta_rx_pending(&sta) ? 10 : 50);
    if (sta.phase == STA_SCANNING || sta.csa.target) {
        int64_t left = (sta.csa.target ? sta.csa.due_ms : sta.deadline_ms) - now_ms();
        if (left < 50) {
            wait = left > 0 ? pdMS_TO_TICKS(left - 1) + 1 : sta.csa.target ? 1 : 0;
        }
    }
#ifdef CEDARMAC_SAVED_SCAN
    if (sta.phase == STA_SCANNING && sta.networks.batch.pending && !sta.candidates.confirming) {
        wait = 1;
    }
#endif
    if (sta.key_reply.frame || sta.sa_query.until_ms || sta.roam.phase ||
        sta.btm.phase || sta_mbo_pending(&sta) || rrm_busy(&sta.rrm)) {
        wait = 1;
    }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
#ifdef CONFIG_CEDARMAC_ESPNOW
    if (sleep_until && plan.until < sleep_until) {
        sleep_until = ps_limit_doze(&ps, esp_timer_get_time(), sleep_until, plan.until);
    }
#endif
    if (sleep_until) {
        modem_wait(&cause);
        return cause;
    }
    if (ps.mode != PS_ACTIVE) {
        wait = 1; // Check DTIM group delivery and missed beacon deadlines.
    }
#if defined(CONFIG_CEDARMAC_IDF_API) && defined(CONFIG_CEDARMAC_ESPNOW)
    // An unassociated station has no TIM. Never extend a scan, join,
    // channel visit or pending transmission with a connectionless nap.
    if (idf.disconnected_pm && idf.mode == WIFI_MODE_STA && !idf.connected &&
        !idf.connecting && !idf.roaming && !link_up && !tx.busy[TXQ_CTRL] &&
        !tx.busy[TXQ_DATA] && effective_policy() != CEDARMAC_PS_NONE &&
        !net_port_pending(&port)) {
        radio_wait_t nap = {.timer = wake_timer, .interrupt = mac_interrupt, .head = rx_queue.head};
        if (now_radio_doze(&nap, plan, &cause)) {
            return cause;
        }
    }
#endif
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    unsigned ms = idf_scan_wait(now_ms());
    unsigned visit_ms = idf_visit_wait();
    if (visit_ms < ms) {
        ms = visit_ms;
    }
    if (ms < 50) {
        TickType_t remaining = ms ? pdMS_TO_TICKS(ms - 1) + 1 : 0;
        if (remaining < wait) {
            wait = remaining;
        }
    }
#endif
#ifdef WITH_SOFTAP
    // Keep the AP's client timers responsive between beacon alarms.
    if (wait > pdMS_TO_TICKS(20)) {
        wait = pdMS_TO_TICKS(20);
    }
#endif
#if defined(CONFIG_CEDARMAC_ESPNOW) || defined(CONFIG_CEDARMAC_BT_COEX)
    int64_t edge = 0;
#ifdef CONFIG_CEDARMAC_ESPNOW
    edge = plan.edge;
#endif
#ifdef CONFIG_CEDARMAC_BT_COEX
    edge = idf_coex_wait(esp_timer_get_time(), edge);
#endif
    radio_wait_on(wake_timer, edge, wait, &cause);
#else
    xTaskNotifyWait(0, UINT32_MAX, &cause, wait);
#endif
    return cause;
}

static void roam_service(int64_t now)
{
    bool available = !sta.shared_channel && !sta.sa_query.until_ms;
#ifdef CONFIG_CEDARMAC_IDF_API
    if (idf_visit_busy()) {
        return;
    }
    available &= !idf.scanning && !idf.transmitting && idf.connected;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    available &= !now_active();
#endif
    if (available && sta_roam_automatic(&sta, now) && !sta_rrm_request(&sta, now, true)) {
        sta_roam_start(&sta, NULL, 0, now);
    }
    bool ready = !tx.busy[TXQ_CTRL];
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (sta_mbo_pending(&sta) || rrm_busy(&sta.rrm) || sta.btm.phase || sta.roam.phase) {
        ps_activity(&ps, esp_timer_get_time());
        ready &= ps.mode == PS_ACTIVE;
    }
#endif
    if (rrm_busy(&sta.rrm)) {
        sta_rrm_step(&sta, now, ready);
    }
#ifdef CONFIG_CEDARMAC_ESPNOW
    ready &= now_radio_idle();
#endif
#ifdef CONFIG_CEDARMAC_MBO
    if (ready && !tx.busy[TXQ_CTRL]) {
        sta_mbo_step(&sta);
    }
#endif
    if (sta.btm.phase) {
        handle_event(sta_btm_step(&sta, now, available, ready && !tx.busy[TXQ_DATA]));
    }
    if (sta.roam.phase) {
        ready &= !tx.busy[TXQ_CTRL] && !tx.busy[TXQ_DATA];
        if (sta.roam.phase == ROAM_HOME) {
            ready &= !sta_rx_pending(&sta) && !sta_tx_ba_waiting(&sta);
        }
        sta.roam.cancel |= !available;
        handle_event(sta_roam_step(&sta, now, ready));
    }
#ifdef CONFIG_CEDARMAC_IDF_API
    idf.roaming = sta.roam.phase || sta.btm.phase || sta.reassociating;
#endif
}

#if defined(CONFIG_CEDARMAC_IDF_API) && !defined(CONFIG_CEDARMAC_STA_ONLY)
static void visit_service(void)
{
    if (!idf_visit_busy()) {
        return;
    }
    bool ready = !tx.busy[TXQ_CTRL] && !tx.busy[TXQ_DATA] && now_radio_idle();
    bool conflict = sta.sa_query.until_ms || sta.csa.target || sta.roam.phase ||
                    sta.btm.phase || sta.reassociating ||
                    rrm_busy(&sta.rrm) || sta.key_reply.frame;
    if (link_up) {
        ready &= !sta_rx_pending(&sta) && !sta_tx_ba_waiting(&sta);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
        ps_activity(&ps, esp_timer_get_time());
        // Reassert PM=1 directly if the AP is already buffering. A
        // wake-then-sleep exchange would stall behind PM=0 recovery.
        ready &= ps.mode == PS_ACTIVE || (ps.mode == PS_BUFFERED && idf_visit_leaving());
#endif
    }
    idf_visit_tick(ready, conflict);
}
#endif

static void radio_step(void)
{
    esp32_radio_handle_irq(wait_for_work());
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_sync(ESP32_WMAC);
#endif
    finish_tx();
#ifdef CONFIG_CEDARMAC_DISCONNECTED_SLEEP
    bool scan_sleep = effective_policy() != CEDARMAC_PS_NONE;
    if (scan_sleep != sta.scan_sleep) {
        sta_set_scan_sleep(&sta, scan_sleep);
    }
#endif
    drain_rx();
#ifdef WITH_SOFTAP
    softap_radio_service();
    if (!link_up && esp_timer_get_time() >= next_noise_us) {
        measure_noise(esp_timer_get_time());
        next_noise_us = esp_timer_get_time() + noise_period_us(SOFTAP_BEACON_TU);
    }
#endif
    int64_t now = now_ms();
    // A beacon can win the race with probe TX completion. Let that
    // interrupt free the slot before counting an authentication attempt.
    if (sta.phase == STA_AUTHENTICATING && !sta.attempts && tx.busy[TXQ_CTRL] &&
        now - sta.deadline_ms < TX_WAIT_MS) {
        return;
    }
#ifdef CONFIG_CEDARMAC_IDF_API
#ifndef CONFIG_CEDARMAC_STA_ONLY
    visit_service();
#endif
    idf_scan_tick(now);
    if (!idf_visit_paused() && idf_join_tick(&sta, now)) {
        handle_event(sta_tick(&sta, now));
    }
#else
    handle_event(sta_tick(&sta, now));
#endif
    if (link_up && sta.phase == STA_ASSOCIATED) {
        roam_service(now);
    }
    bool paused = sta_tx_paused(&sta, now_ms()) || sta.roam.phase > ROAM_HOME ||
                  sta.btm.phase >= BTM_ACK || sta.reassociating;
#ifdef CONFIG_CEDARMAC_IDF_API
    paused |= idf_visit_paused();
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    tx_sequences_t *ap_seq = NULL;
#ifdef WITH_SOFTAP
    ap_seq = softap_radio_sequences();
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
    bool home = !paused && idf_now_ready(tuned_channel);
    now_home(home ? tuned_channel : 0, home && idf_station(), home && idf_ap());
#else
    bool home = !paused && !sta.roam.phase && !sta.btm.phase && (link_up || ap_seq);
    now_home(home ? tuned_channel : 0, home && link_up, home && ap_seq != NULL);
#endif
    now_radio_service(&tx.seq, ap_seq);
#endif
    if (paused) {
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
        ps_activity(&ps, esp_timer_get_time());
#endif
        return;
    }
    if (link_up) {
        maintain_phy();
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
        if (power_management()) {
            return;
        }
#endif
        // A direct decline can arrive in power save. Let the station
        // finish waking before the reply, but keep data behind it.
        if (sta.btm.phase == BTM_REPLY) {
            return;
        }
        queue_data();
        if (next_dhcp_check && now_ms() >= next_dhcp_check) {
            esp_netif_ip_info_t ip = {0};
            esp_netif_get_ip_info(port.iface, &ip);
#ifdef CONFIG_CEDARMAC_IDF_API
            // Keep the default event loop free to call esp_wifi_stop()
            // from its own handlers, including after losing an address.
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
            atomic_store(&has_ip, ip.ip.addr != 0);
#endif
            next_dhcp_check = now_ms() + (ip.ip.addr ? 5000 : 500);
#else
            if (!ip.ip.addr) {
                ESP_LOGW(CLIENT_TAG, "Still waiting for DHCP. RX %u, beacons %u, "
                         "protected %u, delivered %u, TX %u, failed %u",
                         rx_frames, rx_beacons, rx_protected, rx_delivered, tx_frames, tx_failed);
                next_dhcp_check = now_ms() + 30000;
            } else {
                next_dhcp_check = 0;
            }
#endif
        }
    }
}

static void bind_station(void)
{
    sta.submit = submit_protocol;
    sta.mobility.tune = roam_tune;
    sta.mobility.selected = roam_selected;
#ifdef CONFIG_CEDARMAC_NEIGHBOR_REPORTS
    sta.rrm.enabled = true;
#endif
#ifdef CONFIG_CEDARMAC_BSS_TRANSITION
    sta.btm.enabled = true;
#endif
#ifdef CONFIG_CEDARMAC_FAST_TRANSITION
    sta.ft_enabled = true;
#endif
#ifdef CONFIG_CEDARMAC_ROAMING
    sta.mobility.enabled = true;
    sta.mobility.threshold = CONFIG_CEDARMAC_ROAM_THRESHOLD;
    sta.mobility.gain = CONFIG_CEDARMAC_ROAM_GAIN;
#endif
    sta.deliver = deliver;
#ifdef CONFIG_CEDARMAC_AIRKISS
    if (sc_airkiss_pending()) {
        sta.deliver = deliver_airkiss;
    }
#endif
    sta.observe = observe_data;
#ifdef CONFIG_CEDARMAC_UAPSD
    sta.uapsd = CONFIG_CEDARMAC_UAPSD_ACS;
#endif
#ifdef CONFIG_CEDARMAC_SHORT_GI
    sta.allow_sgi = true;
#endif
#ifdef CONFIG_CEDARMAC_RX_AMPDU
    sta.configure_ba = configure_ba;
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    sta.on_beacon = delivery_beacon;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
    sta.sync_clock = sync_beacon;
#elif defined(CONFIG_CEDARMAC_IDF_API)
    sta.sync_clock = idf_beacon;
#endif
}

#ifndef CONFIG_CEDARMAC_IDF_API
static void radio_task(void *arg)
{
    net_port_action(&port, esp_netif_action_start);
    ESP_ERROR_CHECK(esp32_radio_init());
    prepare_rx();
    resume_scan();
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&mac_interrupt));
    // A first-channel probe can get a response as soon as TX completes.
    handle_event(sta_tick(&sta, now_ms()));
#ifdef CONFIG_CEDARMAC_APSTA_FIXED
    ESP_ERROR_CHECK(softap_radio_start(sta.channel));
    softap_radio_service();
#endif

    for (;;) {
        radio_step();
    }
}

esp_err_t cedarmac_set_power_save(cedarmac_ps_t policy)
{
    if (policy != CEDARMAC_PS_NONE && policy != CEDARMAC_PS_MIN_MODEM &&
        policy != CEDARMAC_PS_MAX_MODEM) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!port.worker) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    // Wake the radio task so a shorter policy need not wait for a long nap.
    if (atomic_exchange(&requested_policy, policy) != policy) {
        xTaskNotify(port.worker, 0, eNoAction);
    }
    return ESP_OK;
#else
    return policy == CEDARMAC_PS_NONE ? ESP_OK : ESP_ERR_NOT_SUPPORTED;
#endif
}

esp_err_t cedarmac_set_modem_sleep(bool enabled)
{
    return cedarmac_set_power_save(enabled ? DEFAULT_SLEEP_POLICY : CEDARMAC_PS_NONE);
}

esp_err_t cedarmac_start(void)
{
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    return cedarmac_start_with_listen_interval(CONFIG_CEDARMAC_LISTEN_INTERVAL);
#else
    return cedarmac_start_with_listen_interval(STA_DEFAULT_LISTEN_INTERVAL);
#endif
}

// Undo a startup that failed before the radio task took ownership, so
// the application can try again. Safe at any point after sta_init().
static esp_err_t abandon_start(esp_err_t err)
{
#ifdef CONFIG_CEDARMAC_APSTA
    softap_radio_abandon();
#endif
#ifdef CONFIG_CEDARMAC_BENCHMARK
    esp_event_handler_unregister(CEDARMAC_REPORT, 0, print_report);
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    esp_event_handler_unregister(PS_REPORT, 0, print_ps);
    esp_event_handler_unregister(IP_EVENT, ESP_EVENT_ANY_ID, ip_status);
#endif
#ifdef WITH_WAKE_TIMER
    if (wake_timer) {
        esp_timer_delete(wake_timer);
        wake_timer = NULL;
    }
#endif
    net_port_close(&port);
    sta_deinit(&sta);
    return err;
}

static esp_err_t prepare_start(void)
{
    ESP_RETURN_ON_ERROR(net_port_open(&port, NET_PORT_STA, sta.mac), CLIENT_TAG, "Create station interface");
#ifdef WITH_WAKE_TIMER
    const esp_timer_create_args_t alarm = {.callback = wake_radio, .name = "cedarmac"};
    ESP_RETURN_ON_ERROR(esp_timer_create(&alarm, &wake_timer), CLIENT_TAG, "Create wake timer");
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, ip_status, NULL),
                        CLIENT_TAG, "Register station IP status");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(PS_REPORT, 0, print_ps, NULL),
                        CLIENT_TAG, "Register modem sleep reporting");
#endif
#ifdef CONFIG_CEDARMAC_BENCHMARK
    ESP_RETURN_ON_ERROR(esp_event_handler_register(CEDARMAC_REPORT, 0, print_report, NULL),
                        CLIENT_TAG, "Register radio reporting");
#endif
#ifdef CONFIG_CEDARMAC_APSTA
    ESP_RETURN_ON_ERROR(softap_radio_prepare(), CLIENT_TAG, "Prepare shared AP");
#endif
    return ESP_OK;
}

esp_err_t cedarmac_start_with_listen_interval(unsigned beacons)
{
    if (port.worker || port.iface) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!beacons || beacons > UINT16_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t factory[6];
    ESP_RETURN_ON_ERROR(esp_read_mac(factory, ESP_MAC_WIFI_STA), CLIENT_TAG, "Read MAC");
    unsigned channel = TEST_CHANNEL;
#ifdef CONFIG_CEDARMAC_APSTA_FIXED
    channel = softap_radio_channel();
#elif defined(CONFIG_CEDARMAC_APSTA) && defined(CONFIG_CEDARMAC_SCAN_FALLBACK)
    if (channel > STA_SCAN_CHANNELS) {
        channel = 0;
    }
#endif
    if (!sta_init(&sta, factory, TEST_SSID, channel)) {
        return ESP_ERR_INVALID_ARG;
    }
    sta.listen_interval = beacons;
#ifdef CONFIG_CEDARMAC_STRONGEST_AP
    sta.strongest = true;
#endif
#ifdef CONFIG_CEDARMAC_DIRECTED_SCAN
    sta.scan_mode = STA_SCAN_DIRECTED;
#elif defined(CONFIG_CEDARMAC_ACTIVE_SCAN)
    sta.scan_mode = STA_SCAN_ACTIVE;
#endif
#ifdef CONFIG_CEDARMAC_SCAN_FALLBACK
    sta.scan_fallback = sta.configured_channel != 0;
#endif
#ifdef CONFIG_CEDARMAC_APSTA_FIXED
    if (!sta_share_channel(&sta, channel)) {
        return abandon_start(ESP_ERR_INVALID_ARG);
    }
#endif
    bind_station();
#ifdef CONFIG_CEDARMAC_HT
    sta.ht_enabled = true;
#endif
#ifdef CONFIG_CEDARMAC_HT40
    sta.allow_ht40 = true;
#endif
#ifdef CEDARMAC_SAVED_NETWORKS
    bool fallback = false, apsta = false;
#ifdef CONFIG_CEDARMAC_SCAN_FALLBACK
    fallback = true;
#endif
#ifdef CONFIG_CEDARMAC_APSTA
    apsta = true;
#endif
    if (!sta_saved(&sta, saved_networks, sizeof(saved_networks) / sizeof(saved_networks[0]),
                   fallback, apsta)) {
        return abandon_start(ESP_ERR_INVALID_STATE);
    }
#elif defined(CEDARMAC_PRIVATE_PROFILE)
    if (!sta_secure(&sta, TEST_SECURITY, network_pmk, submit_protocol)) {
        return abandon_start(ESP_ERR_NO_MEM);
    }
#endif
    esp_err_t err = prepare_start();
    if (err != ESP_OK) {
        return abandon_start(err);
    }
#ifdef CONFIG_CEDARMAC_APSTA
    const unsigned stack = 20480;
#else
    const unsigned stack = 16384;
#endif
    ESP_LOGI(CLIENT_TAG, "ESP32 station " MACSTR, MAC2STR(sta.mac));
    if (xTaskCreatePinnedToCore(radio_task, "cedarmac", stack, NULL, 22, &port.worker, 0) != pdPASS) {
        return abandon_start(ESP_ERR_NO_MEM);
    }
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_init(notify_radio);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW
#ifdef CONFIG_CEDARMAC_APSTA
    now_attach(sta.mac, softap_radio_mac(), notify_radio);
#else
    now_attach(sta.mac, NULL, notify_radio);
#endif
#endif
    return ESP_OK;
}
#else

net_port_t *idf_sta_port(void)
{
    return &port;
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
bool idf_now_busy(void)
{
    return now_active();
}

bool idf_now_idle(void)
{
    return now_idle() && now_radio_idle();
}

esp_err_t idf_radio_send(const idf_tx_t *request)
{
    if (sta_tx_paused(&sta, now_ms()) || sta.roam.phase || sta.reassociating) {
        return ESP_ERR_WIFI_STATE;
    }
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    if (link_up) {
        ps_activity(&ps, esp_timer_get_time());
    }
#endif
    tx_sequences_t *seq = request->role == WIFI_IF_AP ? softap_radio_sequences() : &tx.seq;
    return now_radio_raw(request, seq);
}

bool idf_now_detach(void)
{
    return now_detach();
}
#endif

void idf_radio_inactive(wifi_interface_t role, unsigned seconds)
{
    if (role == WIFI_IF_STA) {
        sta_set_inactive(&sta, seconds);
    }
#ifdef WITH_SOFTAP
    else {
        softap_radio_inactive(seconds);
    }
#endif
}

esp_err_t idf_radio_tune(uint8_t channel)
{
    return tune_channel(channel, 0);
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
esp_err_t idf_radio_visit(uint8_t channel, wifi_second_chan_t second, bool home)
{
    unsigned secondary = home ? (link_up ? sta.ht.secondary : idf.ap_secondary) :
                         second == WIFI_SECOND_CHAN_ABOVE ? 1 :
                         second == WIFI_SECOND_CHAN_BELOW ? 3 : 0;
    esp_err_t err = tune_channel(channel, secondary);
    if (err == ESP_OK && link_up) {
        wmac_filter(ESP32_WMAC, sta.mac, home ? sta.bssid : NULL);
    }
    return err;
}

bool idf_radio_pm(bool buffer)
{
    if (!link_up || tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) {
        return false;
    }
    bool sent = submit_control(sta_null_data(&sta, control_buf, buffer));
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    // A lost wake ACK needs the same recovery as ordinary modem sleep.
    ps.mode = buffer ? PS_ENTERING : PS_LEAVING;
    null_pending = sent;
    if (!sent) {
        ps_complete(&ps, false, esp_timer_get_time());
    }
#endif
    return sent;
}

void idf_radio_listen(bool enabled)
{
    promiscuous_actions(ESP32_WMAC, enabled);
}
#endif

esp_err_t idf_radio_country(const wifi_country_t *country)
{
    uint16_t channels = idf_country_channels(country);
    if (sta.csa.target && !sta_in_channels(channels, sta.csa.target)) {
        return ESP_ERR_WIFI_STATE;
    }
    esp_err_t err = esp_phy_update_country_info(country->cc);
    if (err == ESP_OK) {
        radio_phy_limit(idf.tx_power, country->max_tx_power);
        sta.channels = channels;
        sta.probe_channels = country->policy == WIFI_COUNTRY_POLICY_AUTO ?
                             channels & STA_DEFAULT_CHANNELS : channels;
    }
    return err;
}

bool idf_probe(const uint8_t *frame, size_t len)
{
    return submit_protocol(frame, len);
}

#ifdef CONFIG_CEDARMAC_IBSS
static void send_ibss(ibss_t *s, int64_t now)
{
    if (!link_up || tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) {
        return;
    }
    size_t n = ibss_control(s, now, control_buf);
    if (n) {
        control_frame = (tx_frame_t){.payload = control_buf, .len = n, .rate = TX_CCK_1};
        control_epoch = s->generation;
        if (!start_tx(TXQ_CTRL, &control_frame, 0)) {
            ++tx_failed;
            s->last_beacon = false;
        }
        return;
    }
    if (s->beacon_us) {
        return; // Defer new data while competing for this beacon.
    }
    for (unsigned i = 0; i < NET_PORT_STA_DEPTH; ++i) {
        net_packet_t *p = net_port_take(&port);
        if (!p) {
            return;
        }
        n = ibss_encapsulate(s, p->bytes, p->length, data_buf);
        free(p);
        if (n) {
            data_frame = (tx_frame_t){.payload = data_buf, .len = n, .rate = TX_CCK_1};
            data_epoch = s->generation;
            data_attempt = 0;
            ++tx_frames;
            tx_failed += !start_tx(TXQ_DATA, &data_frame, 0);
            return;
        }
        ++tx_failed;
    }
}

static void ibss_radio_step(ibss_t *s)
{
    rx_services_sync(ESP32_WMAC);
    finish_tx();
    drain_rx();
    int64_t now = esp_timer_get_time();
    ibss_tick(s, now, esp_random());
    ibss_link(s);
    send_ibss(s, now);
    if (now >= next_noise_us) {
        esp32_radio_check_noise(NULL);
        next_noise_us = now + noise_period_us(IBSS_BEACON_TU);
    }
    int64_t edge = ibss_deadline(s);
    if (edge && edge <= now && (tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA])) {
        edge = now + 1000; // A DMA completion normally wakes us first.
    }
    uint32_t cause = 0;
    radio_wait_on(wake_timer, edge, pdMS_TO_TICKS(25) + 1, &cause);
    esp32_radio_handle_irq(cause);
}
#endif

void idf_radio_step(void)
{
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss) {
        ibss_radio_step(idf.ibss);
        return;
    }
#endif
    radio_step();
}

void idf_radio_stats(idf_stats_t *s)
{
    s->rx_pool = RX_POOL;
    s->rx_invalid = rx_invalid;
    s->rx_chains = rx_chains;
    s->channel = tuned_channel;
    s->secondary = tuned_secondary;
    if (idf_station()) {
        s->sta_queue = net_port_depth(&port);
        s->sta_drops = atomic_load(&port.drops);
        s->sta_waits = atomic_load(&port.waits);
        s->sta_wait_peak_us = atomic_load(&port.wait_peak_us);
        s->sta_wait_timeouts = atomic_load(&port.wait_timeouts);
        s->sta_nomem = atomic_load(&port.no_memory);
        s->netif_nomem = atomic_load(&port.input_no_memory);
        s->netif_drops = rx_netif_drops;
        rx_summary_t w = rx_summary();
        s->rx_skipped = w.skipped;
        s->rx_skip_bar = w.skipped_bar;
        s->rx_skip_timeout = w.skipped_timeout;
        s->rx_nomem = w.no_memory;
        s->rx_ampdu = rx_ampdu;
#ifdef CONFIG_CEDARMAC_TX_AMSDU
        s->tx_amsdu = tx_amsdu;
#endif
        s->rx_ba_window = w.size;
        s->rx_ba_active = w.active;
        s->rx_ba_received = received_tids;
#ifdef CONFIG_CEDARMAC_FRAGMENT
        s->reassembled = sta.reassembled;
#endif
        s->tx_acked = ht_acked;
        s->delivered = rx_delivered;
#ifdef CONFIG_CEDARMAC_TX_AMPDU
        s->tx_ba_acked = aggregate.acked;
        s->tx_ba_active = sta_tx_ba_active(&sta);
        s->tx_ba_confirmed = aggregate.confirmed_tids;
#endif
        s->sta_rx = rx_frames;
        s->sta_tx = tx_frames;
        s->sta_retries = tx_retries;
        s->sta_failures = tx_failed;
        s->sta_collisions = tx_collisions;
        s->sta_timeouts = tx_timeouts;
        s->tx_busy = tx.busy[TXQ_CTRL] + tx.busy[TXQ_DATA];
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
        if (link_up) {
            s->ps_effective = atomic_load(&has_ip) ? effective_policy() : CEDARMAC_PS_NONE;
            s->naps = cycles;
            s->buffered = ps.buffered;
            s->wake_failures = ps.wake_failures;
            s->tim_retries = ps.tim_retries;
#ifdef CONFIG_CEDARMAC_UAPSD
            s->uapsd = sta.ht.uapsd;
            s->triggers = ps.triggers;
            s->service_frames = ps.delivered;
            s->service_ends = ps.ended;
            s->service_wakes = ps.recoveries;
#endif
            s->missed = ps.missed;
            s->off_us = off_us;
            s->longest_us = longest_us;
        }
#endif
    }
#ifdef WITH_SOFTAP
    if (idf_ap()) {
        idf_ap_stats(s);
    }
#endif
}

static void start_station_port(void)
{
    port.worker = xTaskGetCurrentTaskHandle();
    net_port_action(&port, esp_netif_action_start);
}

static void release_station_port(void)
{
    if (port.worker) {
        net_port_action(&port, esp_netif_action_stop);
    }
    idf_release_port(NET_PORT_STA);
}

static void attach_peers(void)
{
#ifdef CONFIG_CEDARMAC_ESPNOW
    if (idf_station() || idf_ap()) {
        now_attach(idf_station() ? idf.mac[WIFI_IF_STA] : NULL,
                   idf_ap() ? idf.mac[WIFI_IF_AP] : NULL, notify_radio);
        now_home(idf.home, idf_station(), idf_ap());
        if (idf_station() && idf.wake_interval) {
            ESP_ERROR_CHECK(now_set_interval(idf.wake_interval));
        }
    }
#endif
}

#ifdef WITH_SOFTAP
esp_err_t idf_radio_stage_mode(wifi_mode_t next, uint8_t home)
{
    if (tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA] ||
        (idf_ap() && !mode_ap(next) && !softap_radio_idle())) {
        return ESP_ERR_WIFI_STATE;
    }
    if (!idf_station() && mode_sta(next)) {
        return idf_open_port(NET_PORT_STA);
    }
    if (!idf_ap() && mode_ap(next)) {
        esp_err_t err = softap_radio_prepare();
        return err == ESP_OK ? softap_radio_start(home) : err;
    }
    return ESP_OK;
}

void idf_radio_finish_mode(wifi_mode_t other, bool applied)
{
    // idf.mode is the final set of roles, even if staging or NVS failed.
    // Release only the unused side. Retained ports never see a stop.
    if (mode_ap(other) && !idf_ap()) {
        softap_radio_stop();
    }
    if (mode_sta(other) && !idf_station()) {
        release_station_port();
    }
    if (applied && mode_sta(other) != idf_station()) {
        wmac_filter(ESP32_WMAC, idf_station() ? idf.mac[WIFI_IF_STA] : NULL, NULL);
        if (idf_station()) {
            start_station_port();
        }
    }
    attach_peers();
}
#endif

static void release_roles(void)
{
#ifdef WITH_SOFTAP
    if (idf_ap()) {
        softap_radio_stop();
    }
#endif
#ifdef WITH_WAKE_TIMER
    if (wake_timer) {
        esp_timer_stop_blocking(wake_timer, portMAX_DELAY);
        esp_timer_delete(wake_timer);
        wake_timer = NULL;
    }
#endif
    if (idf_station()) {
        release_station_port();
    }
}

static esp_err_t prepare_roles(void)
{
    if (idf_station()) {
        ESP_RETURN_ON_ERROR(idf_open_port(NET_PORT_STA), CLIENT_TAG, "Station interface");
    }
#ifdef WITH_WAKE_TIMER
    if (idf_station() || idf_ap()) {
        const esp_timer_create_args_t alarm = {
            .callback = wake_radio, .arg = xTaskGetCurrentTaskHandle(), .name = "cedarmac"
        };
        ESP_RETURN_ON_ERROR(esp_timer_create(&alarm, &wake_timer), CLIENT_TAG, "Wake timer");
    }
#endif
#ifdef WITH_SOFTAP
    return idf_ap() ? softap_radio_prepare() : ESP_OK;
#else
    return ESP_OK;
#endif
}

esp_err_t idf_radio_start(uint8_t first)
{
    // No task owns an interface until the radio is ready. Failed starts
    // unwind allocations without releasing application-owned netifs.
    esp_err_t err = prepare_roles();
    if (err == ESP_OK) {
        err = esp32_radio_init();
    }
    if (err != ESP_OK) {
        release_roles();
        return err;
    }
    tuned_channel = tuned_secondary = 0;
    tx = (tx_dma_t){0};
    rx_frames = rx_beacons = tx_frames = tx_failed = 0;
    rx_protected = rx_delivered = rx_invalid = rx_chains = 0;
    rx_netif_drops = rx_ampdu = ht_acked = 0;
    received_tids = 0;
#ifdef CONFIG_CEDARMAC_TX_AMPDU
    aggregate = (tx_ampdu_t){0};
    eligible_tids = 0;
#endif
    tx_retries = tx_collisions = tx_timeouts = 0;
    sta = (station_t){.deadline_ms = INT64_MAX};
    err = idf_radio_country(&idf.country);
    if (err == ESP_OK) {
        err = tune_channel(first, idf.ap_secondary);
    }
    if (err == ESP_OK && first != idf.home) {
        err = idf_radio_tune(idf.home);
    }
    if (err != ESP_OK) {
        esp32_radio_close(NULL);
        release_roles();
        return err;
    }
    prepare_rx();
    wmac_filter(ESP32_WMAC, idf_station() ? idf.mac[WIFI_IF_STA] : NULL, NULL);
    err = esp32_radio_enable_rx(&mac_interrupt);
    if (err != ESP_OK) {
        release_roles();
        return err;
    }
    if (idf_station()) {
        start_station_port();
    }
#ifdef WITH_SOFTAP
    if (idf_ap()) {
        err = softap_radio_start(idf.home);
        if (err != ESP_OK) {
            release_roles();
            esp32_radio_close(mac_interrupt);
            mac_interrupt = NULL;
            return err;
        }
    }
    next_noise_us = esp_timer_get_time() + noise_period_us(SOFTAP_BEACON_TU);
#endif
    atomic_store(&radio_worker, xTaskGetCurrentTaskHandle());
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_radio(notify_radio);
#endif
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss) {
        link_up = false;
        if (idf.ibss->config.create) {
            idf.ibss->create_us = esp_timer_get_time() + IBSS_SURVEY_US;
        }
        return ESP_OK;
    }
#endif
    attach_peers();
    return ESP_OK;
}

#ifdef CONFIG_CEDARMAC_IBSS
static void drain_station_tx(void);
#endif

esp_err_t idf_radio_stop(void)
{
#ifdef CONFIG_CEDARMAC_IBSS
    if (idf.ibss) {
        ++idf.ibss->generation;
        idf.ibss->status.active = false;
        ibss_link(idf.ibss);
        drain_station_tx();
    }
#endif
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_services_radio(NULL);
#endif
    atomic_store(&radio_worker, NULL);
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_keys(ESP32_WMAC);
#endif
    release_roles();
    esp_err_t result = esp32_radio_close(mac_interrupt);
#ifdef CONFIG_CEDARMAC_ESPNOW
    now_radio_closed();
#endif
    mac_interrupt = NULL;
    return result;
}

bool idf_radio_roam(const uint8_t *target, uint8_t channel)
{
    return sta_roam_start(&sta, target, channel ? 1u << channel : 0, now_ms());
}

bool idf_radio_rrm(bool request)
{
    return sta.rrm.supported && (!request || sta_rrm_request(&sta, now_ms(), false));
}

bool idf_radio_btm(const idf_btm_query_t *query)
{
    return sta.btm.supported && (!query || sta_btm_query(&sta, query->reason, &query->candidates, now_ms()));
}

#ifdef CONFIG_CEDARMAC_ESPNOW
// Withdraw the channel before a retune. This stops retries, so at most
// one attempt remains on the air. The radio loop restores the channel.
static bool suspend_peers(void)
{
    now_home(0, false, false);
    idf_radio_drain_aux();
    return now_radio_idle();
}
#endif

esp_err_t idf_radio_join(const idf_seen_t *target)
{
    idf_profile_t *p = &idf.profiles[WIFI_IF_STA];
    const wifi_sta_config_t *c = &p->config.sta;
    if (tx.busy[TXQ_DATA] || tx.busy[TXQ_CTRL]) {
        finish_tx();
        if (tx.busy[TXQ_DATA] || tx.busy[TXQ_CTRL]) {
            return ESP_ERR_WIFI_STATE;
        }
    }
    uint8_t channel = idf_ap() ? idf.home : c->channel;
    if (channel && !sta_in_channels(idf.channels, channel)) {
        return ESP_ERR_INVALID_ARG;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW
    // A join on the AP's own 20 MHz channel does not retune.
    if ((!idf_ap() || tuned_secondary) && !suspend_peers()) {
        return ESP_ERR_WIFI_STATE;
    }
#endif
    if (!sta_init(&sta, idf.mac[WIFI_IF_STA], p->ssid, channel)) {
        return ESP_ERR_INVALID_ARG;
    }
    bind_station();
#ifdef CONFIG_CEDARMAC_WDS
    sta.wds = idf.wds.count ? &idf.wds : NULL;
#endif
    sta.listen_interval = c->listen_interval;
    sta.channels = idf.channels;
    sta.probe_channels = idf.probe_channels;
    sta.next_channel = channel ? channel : idf.country.schan;
    sta.disable_11b = idf.disable_11b[WIFI_IF_STA];
    sta.ht_enabled = idf.protocol[WIFI_IF_STA] & WIFI_PROTOCOL_11N;
    sta.allow_ht40 = !idf_ap() && idf_bandwidth(WIFI_IF_STA) == WIFI_BW40 && idf_country_ht40(&idf.country);
    sta.scan_fallback = !idf_ap() && channel;
    sta.shared_channel = idf_ap();
#ifdef CONFIG_CEDARMAC_UAPSD
    if (idf_ap()) {
        sta.uapsd = 0;
    }
#endif
    sta.mobility.pinned = c->bssid_set;
    sta.mobility.floor = c->threshold.rssi;
    sta.rrm.enabled = c->rm_enabled;
#ifdef CONFIG_CEDARMAC_RRM_MEASUREMENTS
    sta.rrm.power_quarter_dbm = radio_phy_power;
#endif
    sta.rrm.report = idf_neighbor_report;
    sta.btm.enabled = c->btm_enabled && !idf_ap();
    sta.ft_enabled = c->ft_enabled;
    sta.strongest = c->scan_method == WIFI_ALL_CHANNEL_SCAN;
    sta.try_candidates = !target && (sta.strongest || c->failure_retry_cnt);
    sta.sort_security = !target && sta.strongest && c->sort_method == WIFI_CONNECT_AP_BY_SECURITY;
    sta.failure_retry_cnt = c->failure_retry_cnt;
#ifdef CONFIG_CEDARMAC_DIRECTED_SCAN
    sta.scan_mode = STA_SCAN_DIRECTED;
#else
    sta.scan_mode = STA_SCAN_ACTIVE;
#endif
    sta_set_inactive(&sta, idf.inactive[WIFI_IF_STA]);
    esp_err_t err = idf_prepare_join(&sta, target);
    if (err != ESP_OK) {
        sta_deinit(&sta);
        sta.deadline_ms = INT64_MAX;
        return err;
    }
    resume_scan();
#ifdef CONFIG_CEDARMAC_SCAN_CONNECT
    if (target) {
        handle_event(STA_FOUND);
    }
#endif
    return ESP_OK;
}

static void drain_station_tx(void)
{
    // Preserve pending DMA buffers until the hardware relinquishes them.
    int64_t limit = now_ms() + TX_WAIT_MS;
    while ((tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) && now_ms() < limit) {
        finish_tx();
        if (tx.busy[TXQ_CTRL] || tx.busy[TXQ_DATA]) {
            uint32_t cause = 0;
            xTaskNotifyWait(0, UINT32_MAX, &cause, 1);
            esp32_radio_handle_irq(cause);
        }
    }
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
void idf_radio_drain_aux(void)
{
    int64_t limit = now_ms() + TX_WAIT_MS;
    while (!now_radio_idle() && now_ms() < limit) {
        now_radio_service(&tx.seq, softap_radio_sequences());
        if (!now_radio_idle()) {
            uint32_t cause = 0;
            xTaskNotifyWait(0, UINT32_MAX, &cause, 1);
            esp32_radio_handle_irq(cause);
        }
    }
}

#endif

void idf_radio_leave(void)
{
    ++sta.tx_epoch;
    drain_station_tx();
    if (link_up && sta.phase == STA_ASSOCIATED && !tx.busy[TXQ_CTRL] &&
        (sta.roam.phase != ROAM_LISTEN || roam_tune(sta.channel, false)) &&
        tuned_channel == sta.channel) {
        uint8_t *body = dot11_start(&sta, control_buf, FC_DISASSOC, 0, sta.bssid);
        put16(body, WIFI_REASON_ASSOC_LEAVE);
        size_t n = personal_uses_pmf(sta.security) ?
                   personal_protect_mgmt(sta.security, control_buf, HEADER + 2, STA_MAX_TX - STA_FCS) :
                   HEADER + 2;
        if (n) {
            submit_control(dot11_end(control_buf, control_buf + n));
        }
        drain_station_tx();
    }
    resume_scan();
    sta_deinit(&sta);
    sta.deadline_ms = INT64_MAX;
    if (idf_radio_tune(idf.home) == ESP_OK) {
        idf.current = idf.home;
    }
}
#endif
