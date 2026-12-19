// SPDX-License-Identifier: MIT
#include "now_radio.h"
#include "esp32_radio.h"
#include "esp_attr.h"
#include "esp_random.h"
#include "rx_info.h"
#include "tx_dma.h"

static DMA_ATTR tx_dma_t tx;
static DMA_ATTR uint8_t frame[NOW_MAX_WIRE + TX_TAILROOM];
static now_tx_t current;
static unsigned attempt;

static void complete(bool sent)
{
    // DMA no longer owns the reusable frame. Drop the plaintext before
    // notifying the application, including after a failed launch.
    volatile uint8_t *bytes = frame;
    for (unsigned i = 0; i < sizeof(frame); ++i) {
        bytes[i] = 0;
    }
    now_complete(sent);
}

static bool launch(void)
{
    unsigned rate = current.rate;
    if (rate >= WIFI_PHY_RATE_MCS0_SGI) {
        rate = TX_HT + 8 + rate - WIFI_PHY_RATE_MCS0_SGI;
    }
    tx_frame_t send = {.payload = frame, .len = current.len, .rate = rate};
    return tx_dma_now(ESP32_WMAC, &tx, &send, current.iface,
                      current.key_slot, attempt, esp_random());
}

bool now_radio_idle(void)
{
    return !tx.busy[TXQ_NOW];
}

void now_radio_service(tx_sequences_t *station, tx_sequences_t *ap)
{
    tx_completion_t status;
    tx_events_t events = tx_dma_now_events(ESP32_WMAC);
    if (tx_dma_finish(ESP32_WMAC, &tx, TXQ_NOW, events, &status)) {
        esp32_radio_tx_complete();
        unsigned limit = frame[4] & 1 ? 0 : TX_RETRY_LIMIT;
        tx_result_t r = tx_result(status.pmd, status.timeout || status.collision,
                                  attempt, limit, 0, 0);
        if (r == TX_RETRY && now_can_retry()) {
            ++attempt;
            if (launch()) {
                return;
            }
        }
        complete(r == TX_ACKED);
    }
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
    attempt = 0;
    if (!current.len || !launch()) {
        complete(false);
    } else if (seq) {
        seq->legacy = tx.seq.legacy;
    }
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
