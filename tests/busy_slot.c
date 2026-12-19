// SPDX-License-Identifier: MIT
// Test station only. Hold each initial clear EAPOL-Key submission
// for 12 ms without blocking the radio task or delaying MAC retries.
#include "../components/cedarmac/tx_dma.h"
#include "esp_timer.h"

extern __typeof__(tx_dma_start) __real_tx_dma_start;

bool __wrap_tx_dma_start(wmac_t *mac, tx_dma_t *tx, tx_queue_t q, const tx_frame_t *frame,
                         const ht_link_t *link, unsigned attempt, uint32_t random)
{
    static int64_t accept_us;
    if (q == TXQ_CTRL && !attempt && tx_clear_key_reply(frame->payload, frame->len)) {
        int64_t now = esp_timer_get_time();
        if (!accept_us) {
            accept_us = now + 12000;
        }
        if (now < accept_us) {
            return false;
        }
        accept_us = 0;
    }
    return __real_tx_dma_start(mac, tx, q, frame, link, attempt, random);
}
