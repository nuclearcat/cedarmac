// SPDX-License-Identifier: MIT
// Passive fixed-channel receiver. Leave the address and auto-ACK filters off.
#include "cedarmac.h"
#include "esp32_radio.h"
#include "promiscuous.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static DMA_ATTR rx_queue_t rx;
static DMA_ATTR uint8_t buffers[RX_POOL][RX_BUFFER_SIZE];
static TaskHandle_t worker;

static void wake(void)
{
    xTaskNotify(worker, 0, eNoAction);
}

static void drain(uint8_t channel)
{
    static uint8_t scratch[RX_MAX_PPDU];
    for (unsigned used = 0; used < RX_POOL; ) {
        const uint8_t *bytes;
        size_t len;
        unsigned count = rx_collect(rx.head, scratch, &bytes, &len);
        if (!count) {
            return;
        }
        promiscuous_receive(bytes, len, channel, 0);
        ESP_ERROR_CHECK(esp32_radio_recycle(&rx, count));
        used += count;
    }
    wake();
}

static void radio(void *arg)
{
    const uint8_t channel = (uintptr_t)arg;
    intr_handle_t interrupt;
    ESP_ERROR_CHECK(esp32_radio_init());
    ESP_ERROR_CHECK(esp32_radio_tune(channel, 0));
    rx_queue_init(&rx, buffers);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx.head;
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&interrupt));
    int64_t noise = esp_timer_get_time() + 307200;
    for (;;) {
        promiscuous_sync(ESP32_WMAC);
        drain(channel);
        int64_t now = esp_timer_get_time();
        if (now >= noise) {
            esp32_radio_check_noise(NULL);
            noise = now + 307200;
        }
        uint32_t cause = 0;
        xTaskNotifyWait(0, UINT32_MAX, &cause, pdMS_TO_TICKS(50));
        esp32_radio_handle_irq(cause);
    }
}

esp_err_t cedarmac_monitor_start(unsigned channel)
{
    if (worker) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!channel || channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xTaskCreatePinnedToCore(radio, "cedarmac-rx", 8192, (void *)(uintptr_t)channel,
                                22, &worker, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    promiscuous_init(wake);
    return ESP_OK;
}
