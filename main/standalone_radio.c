// SPDX-License-Identifier: MIT
// Shared fixed-channel worker. Only ESP-NOW enables an address and auto-ACK.
#include "cedarmac.h"
#include "esp32_radio.h"
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
#include "promiscuous.h"
#endif
#ifdef CONFIG_CEDARMAC_NOW_ONLY
#include "now_radio.h"
#include "esp_mac.h"
static uint8_t local[6];
#endif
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
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
        promiscuous_receive(bytes, len, channel, 0);
#endif
#ifdef CONFIG_CEDARMAC_NOW_ONLY
        now_radio_receive(bytes, len, channel, 0);
#endif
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
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    wmac_filter(ESP32_WMAC, local, local);
#endif
    rx_queue_init(&rx, buffers);
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)rx.head;
    ESP_ERROR_CHECK(esp32_radio_enable_rx(&interrupt));
    int64_t noise = esp_timer_get_time() + 307200;
    for (;;) {
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
        promiscuous_sync(ESP32_WMAC);
#endif
        drain(channel);
#ifdef CONFIG_CEDARMAC_NOW_ONLY
        now_radio_service(NULL, NULL);
#endif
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

#ifdef CONFIG_CEDARMAC_NOW_ONLY
esp_err_t cedarmac_esp_now_start(unsigned channel)
#else
esp_err_t cedarmac_monitor_start(unsigned channel)
#endif
{
    if (worker) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    if (!channel || channel > 11) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = esp_read_mac(local, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) {
        return err;
    }
#else
    if (!channel || channel > 13) {
        return ESP_ERR_INVALID_ARG;
    }
#endif
    if (xTaskCreatePinnedToCore(radio, "cedarmac-radio", 8192, (void *)(uintptr_t)channel,
                                22, &worker, 0) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
    promiscuous_init(wake);
#endif
#ifdef CONFIG_CEDARMAC_NOW_ONLY
    now_attach(local, NULL, wake);
    now_home(channel, true, false);
#endif
    return ESP_OK;
}
