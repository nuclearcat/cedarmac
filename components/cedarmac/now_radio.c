// SPDX-License-Identifier: MIT
#include "cedarmac_time.h"
#include "now_radio.h"
#include "esp32_radio.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "rx_info.h"
#include "tx_dma.h"
#include "wifi_rate.h"
#include <string.h>
#ifdef ESP_PLATFORM
#include "esp_event.h"
#ifdef CONFIG_CEDARMAC_IDF_API
#include "idf_driver.h"
#else
ESP_EVENT_DEFINE_BASE(WIFI_EVENT);
#endif
#endif

static DMA_ATTR tx_dma_t tx;
static WORD_ALIGNED_ATTR uint8_t frame[NOW_MAX_WIRE + TX_TAILROOM];
static now_tx_t current;
static unsigned attempt;
static int64_t retry_at;
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
_Static_assert((int)CEDARMAC_NOW_MAX_RETRIES == (int)TX_NOW_RETRY_LIMIT, "ESP-NOW retry budget");
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
static bool raw, system_sequence, no_ack;
_Static_assert(IDF_RAW_MAX + 4 <= NOW_MAX_WIRE, "Raw frame exceeds shared TX buffer");
#endif

static void clear_frame(void)
{
    volatile uint8_t *bytes = frame;
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        bytes[i] = 0;
    }
}

// Times of the exchange being reported, on the radio task only.
static const tx_completion_t *exchange;

static void complete(bool sent)
{
    bool peer = true;
#ifdef CONFIG_CEDARMAC_IDF_API
    if (raw) {
        raw = peer = false;
        idf_tx_complete(current.iface, current.rate, frame, current.len - 4, sent);
    }
#endif
    // DMA no longer owns the reusable frame. Raw callbacks borrow the
    // frame above. ESP-NOW callbacks never receive the plaintext buffer.
    clear_frame();
    if (peer) {
        now_complete(&current, sent);
    }
}

static bool launch(void)
{
    tx_frame_t send = {.payload = frame, .len = current.len, .rate = wifi_rate_hardware(current.rate)};
#ifdef CONFIG_CEDARMAC_IDF_API
    if (raw) {
        return tx_dma_raw(ESP32_WMAC, &tx, &send, current.iface, system_sequence, no_ack,
                          attempt, esp_random());
    }
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    // Encoding, radio work and timer resolution can all delay a launch.
    if (current.deadline && esp_timer_get_time() >= current.deadline) {
        current.expired = true;
        return false;
    }
#endif
    bool started = tx_dma_now(ESP32_WMAC, &tx, &send, current.iface,
                              current.key_slot, attempt, esp_random());
#if defined(CONFIG_CEDARMAC_ESPNOW_TX_POLICY) || defined(CONFIG_CEDARMAC_ESPNOW_STATS)
    current.attempts += started;
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    current.launch_error = !started;
#endif
    return started;
}

bool now_radio_idle(void)
{
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    if (now_retry_pending()) {
        return false;
    }
#endif
    return !tx.busy[TXQ_NOW] && !retry_at;
}

now_plan_t now_radio_plan(void)
{
    now_plan_t plan = now_schedule(esp_timer_get_time());
    if (!now_radio_idle()) {
        plan.until = 0;
    }
    // DMA is idle between spaced retries. Without an alarm there may
    // be no IRQ before the radio task's ordinary 20 or 50 ms timeout.
    if (retry_at && (!plan.edge || retry_at < plan.edge)) {
        plan.edge = retry_at;
    }
#ifdef ESP_PLATFORM
    if (plan.start) {
        // The worker has restored the PHY. Dispatch outside the peer
        // lock so a handler can immediately submit a transmission.
#ifdef CONFIG_CEDARMAC_IDF_API
        idf_event(WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START, NULL, 0);
#else
        esp_event_post(WIFI_EVENT, WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START, NULL, 0, 0);
#endif
    }
#endif
    return plan;
}

#ifdef ESP_PLATFORM
bool now_radio_doze(const radio_wait_t *wait, now_plan_t plan, uint32_t *cause)
{
    if (!plan.until || !now_active()) {
        return false;
    }
    int64_t now = esp_timer_get_time();
    // With a zero window and default interval, wake on local work.
    // Bound the fallback timeout to the largest API interval.
    int64_t until = plan.until == INT64_MAX ? now + UINT16_MAX * 1000 : plan.until;
    if (until - now < RADIO_MIN_NAP_US) {
        return false;
    }
    return radio_wait_off(wait, until, cause) >= 0;
}
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
esp_err_t now_radio_raw(const idf_tx_t *request, tx_sequences_t *seq)
{
    if (!seq || !now_radio_idle()) {
        return ESP_ERR_WIFI_STATE;
    }
    const idf_frame_t *p = &request->frame;
    if (!p->bytes || p->len < 24 || p->len > IDF_RAW_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(frame, p->bytes, p->len);
    memset(frame + p->len, 0, 4 + TX_TAILROOM);
    current = (now_tx_t){.iface = request->role, .rate = request->rate, .len = p->len + 4};
    tx.seq.legacy = seq->legacy;
    attempt = 0;
    system_sequence = p->system_sequence;
    no_ack = request->no_ack;
    raw = true;
    if (!launch()) {
        raw = false;
        memset(frame, 0, sizeof(frame));
        return ESP_FAIL;
    }
    seq->legacy = tx.seq.legacy;
    return ESP_OK;
}

void now_radio_closed(void)
{
    if (raw) {
        tx.busy[TXQ_NOW] = false;
        complete(false);
    }
}
#endif

static bool retry_allowed(void)
{
#ifdef CONFIG_CEDARMAC_IDF_API
    if (raw) {
        return !no_ack;
    }
#endif
    return now_can_retry();
}

static void start_next(tx_sequences_t *station, tx_sequences_t *ap)
{
    if (tx.busy[TXQ_NOW]) {
        return;
    }
    now_keys(ESP32_WMAC);
    if (!now_take(ESP32_WMAC, frame, &current)) {
        return;
    }
    // Management frames on the same interface share one sequence space.
    tx_sequences_t *seq = current.iface || !station ? ap : station;
    if (seq) {
        tx.seq.legacy = seq->legacy;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    // A resumed packet has already acquired its sequence number.
    attempt = current.attempts;
#else
    attempt = 0;
#endif
    if (!current.len || !launch()) {
        complete(false);
    } else if (seq) {
        seq->legacy = tx.seq.legacy;
    }
}

#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
static void serve_waiting_peer(tx_sequences_t *station, tx_sequences_t *ap)
{
    if (now_defer(&current, frame, retry_at)) {
        retry_at = 0;
        clear_frame();
        start_next(station, ap);
    }
}
#endif

void now_radio_service(tx_sequences_t *station, tx_sequences_t *ap)
{
    if (retry_at) {
        // The descriptor is idle but the peer still owns the frame.
        // Recheck channel ownership before rearming it, including when
        // another radio service woke the task before the retry time.
        bool valid = now_can_retry();
        if (valid && esp_timer_get_time() < retry_at) {
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
            serve_waiting_peer(station, ap);
#endif
            return;
        }
        retry_at = 0;
        if (valid && launch()) {
            return;
        }
        complete(false);
    }
    tx_completion_t status;
    tx_events_t events = tx_dma_now_events(ESP32_WMAC);
    if (tx_dma_finish(ESP32_WMAC, &tx, TXQ_NOW, events, &status)) {
        esp32_radio_tx_complete();
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
        unsigned limit = current.max_retries;
#else
        unsigned limit = TX_NOW_RETRY_LIMIT;
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
        if (raw) {
            limit = TX_RETRY_LIMIT;
        }
#endif
        tx_result_t r = tx_result(status.pmd, status.timeout || status.collision,
                                  attempt, frame[4] & 1 ? 0 : limit, 0, 0);
        if (r == TX_RETRY && retry_allowed()) {
            ++attempt;
            if (attempt > TX_RETRY_LIMIT) {
                // Only ESP-NOW unicast gets the three spaced retries.
                // Keep the same sequence, random value and CCMP counter.
                int64_t now = esp_timer_get_time();
                unsigned delay = 5000u << (attempt - TX_RETRY_LIMIT - 1);
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
                // Release the queue immediately if even the earliest
                // possible retry falls outside this packet's lifetime.
                if (current.deadline && current.deadline - now <= delay) {
                    current.expired = true;
                    complete(false);
                    return;
                }
#endif
                retry_at = now + delay;
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
                serve_waiting_peer(station, ap);
#endif
                return;
            }
            if (launch()) {
                return;
            }
        }
        exchange = r == TX_ACKED && status.timed && !(frame[4] & 1) ? &status : NULL;
        complete(r == TX_ACKED);
        exchange = NULL;
    }
    start_next(station, ap);
}

bool cedarmac_tx_time(uint64_t *sent, uint64_t *acked)
{
    if (!exchange || !sent || !acked) {
        return false;
    }
    *sent = exchange->sent;
    *acked = exchange->acked;
    return true;
}

void now_radio_receive(const uint8_t *b, size_t len, uint8_t channel, uint8_t secondary)
{
    if (!now_active() || !b || len < RX_PREFIX + 4 + NOW_HEADER || len > RX_MAX_PPDU ||
        !(b[3] & 0x30) || (b[7] & 8)) {
        return;
    }
    const uint8_t *status = b + RX_PREFIX;
    unsigned wire = status[0] | ((status[1] & 15u) << 8);
    if (status[3] || status[4] != 0xd0 || wire < 4 + NOW_HEADER || wire > NOW_MAX_WIRE) {
        return;
    }
    size_t expected = RX_PREFIX + ((wire + 3) & ~3u);
    if (len != expected && len + 8 != expected) {
        return;
    }
    size_t stripped = expected - len;
    wifi_pkt_rx_ctrl_t info;
    rx_info(&info, b, channel, secondary, 0);
    info.sig_len = wire;
    now_receive(ESP32_WMAC, status + 4, wire - 4 - stripped, stripped, &info);
}
