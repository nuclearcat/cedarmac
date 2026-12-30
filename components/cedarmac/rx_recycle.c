// SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include "esp32_radio.h"
#include "esp_log.h"

// Rebuild the ring from scratch. All descriptors and buffers are static,
// so a late DMA write can only damage a frame we already gave up.
static void restart_rx(rx_queue_t *queue)
{
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) &= ~WMAC_RX_ENABLE;
    bool idle = esp32_radio_pause();
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) &= ~WMAC_RX_REFRESH;
    rx_queue_init(queue);
    atomic_thread_fence(memory_order_release);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)queue->head;
    esp32_radio_resume();
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) |= WMAC_RX_ENABLE;
    ESP_LOGW("cedarmac-radio", "RX refresh timed out, restarted the receiver%s",
             idle ? "" : " with the MAC busy");
}

esp_err_t esp32_radio_recycle(rx_queue_t *queue, unsigned count)
{
    static unsigned restarts;
    if (rx_rearm(queue, count)) {
        WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)queue->head;
        return ESP_OK;
    }

    // The receiver can run off the old tail during the append. If it
    // did, restart at the first descriptor it has not yet consumed.
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) |= WMAC_RX_REFRESH;
    if (!esp32_radio_wait(WMAC_RX_CONTROL, WMAC_RX_REFRESH, 0)) {
        // Lose the queued frames rather than the whole link. Report an
        // error only if the receiver stays stuck after several restarts.
        if (restarts == RX_RESTART_LIMIT) {
            return ESP_ERR_TIMEOUT;
        }
        ++restarts;
        restart_rx(queue);
        return ESP_OK;
    }
    restarts = 0;
    if (WMAC_REG(ESP32_WMAC, WMAC_RX_NEXT) == WMAC_NO_NEXT) {
        mac_desc_t *next = rx_successor(queue, WMAC_DMA_ADDRESS(WMAC_REG(ESP32_WMAC, WMAC_RX_LAST)));
        if (next) {
            WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)next;
        }
    }
    return ESP_OK;
}
