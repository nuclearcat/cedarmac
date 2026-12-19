// SPDX-License-Identifier: MIT
#include "radio_wait.h"
#include "radio_phy.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static int64_t gate_phy(const radio_wait_t *wait, int64_t until, uint32_t *cause)
{
    // Recheck DMA, IRQs and notifications after quiescing. Work
    // arriving after the final check interrupts the wait below.
    int64_t delay = until - esp_timer_get_time();
    if (delay < RADIO_MIN_NAP_US || !wait->head || !dma_idle(wait->head) ||
        (WMAC_REG(ESP32_WMAC, WMAC_IRQ_STATUS) & WMAC_IRQ_MASK) ||
        xTaskNotifyWait(0, UINT32_MAX, cause, 0) ||
        esp_timer_start_once(wait->timer, delay) != ESP_OK) {
        return 0;
    }
    radio_phy_sleep();
    int64_t off = esp_timer_get_time();
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (wait->light_sleep) {
        radio_phy_allow_light_sleep(true);
    }
#endif
    // DFS can let ticks run ahead of esp_timer. A tick timeout is a
    // fallback. Any notification, even zero, ends the nap.
    int64_t on = off;
    while (on < until) {
        TickType_t ticks = pdMS_TO_TICKS((until - on) / 1000) + 1;
        BaseType_t notified = xTaskNotifyWait(0, UINT32_MAX, cause, ticks);
        on = esp_timer_get_time();
        if (notified == pdTRUE) {
            break;
        }
    }
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (wait->light_sleep) {
        radio_phy_allow_light_sleep(false);
    }
#endif
    ESP_ERROR_CHECK(radio_phy_wake());
    (void)esp_timer_stop(wait->timer);
    return on - off;
}

int64_t radio_wait_off(const radio_wait_t *wait, int64_t until, uint32_t *cause)
{
    // No ISR may touch the MAC while its shared PHY clock is gated.
    ESP_ERROR_CHECK(esp_intr_disable(wait->interrupt));
    int64_t elapsed = esp32_radio_pause() ? gate_phy(wait, until, cause) : -1;
    esp32_radio_resume();
    ESP_ERROR_CHECK(esp_intr_enable(wait->interrupt));
    return elapsed;
}

void radio_wait_on(esp_timer_handle_t timer, int64_t edge, TickType_t ticks, uint32_t *cause)
{
    bool armed = false;
    if (timer && edge && ticks) {
        int64_t left = edge - esp_timer_get_time();
        if (left <= 0) {
            return;
        }
        if (left <= (int64_t)ticks * 1000000 / configTICK_RATE_HZ) {
            armed = esp_timer_start_once(timer, left) == ESP_OK;
            if (!armed) {
                ticks = 1;
            }
        }
    }
    xTaskNotifyWait(0, UINT32_MAX, cause, ticks);
    if (armed) {
        (void)esp_timer_stop(timer);
    }
}
