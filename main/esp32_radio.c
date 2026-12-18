// SPDX-License-Identifier: MIT
#include "esp32_radio.h"
#include "ht.h"

#include "esp_phy_init.h"
#include "esp_private/adc_share_hw_ctrl.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/phy.h"
#include "esp_private/wifi.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/interrupts.h"

// IDF's PHY can optionally notify the MAC of a timer correction after
// sleep. All station and wake deadlines here already use esp_timer.
wifi_mac_time_update_cb_t s_wifi_mac_time_update_cb = NULL;

// Classic ESP32 libphy entry points absent from the public IDF headers.
extern void chip_v7_set_chan_nomac(uint8_t center, uint8_t side);
extern void disable_wifi_agc(void);
extern void enable_wifi_agc(void);
extern void phy_disable_low_rate(void);
extern void bb_wdt_int_enable(uint8_t enable);

static bool wait_for(unsigned offset, uint32_t mask, uint32_t expected)
{
    int64_t deadline = esp_timer_get_time() + 10000;
    do {
        if ((WMAC_REG(ESP32_WMAC, offset) & mask) == expected) {
            return true;
        }
        esp_rom_delay_us(2);
    } while (esp_timer_get_time() < deadline);
    return false;
}

void esp32_radio_resume(void)
{
    WMAC_REG(ESP32_WMAC, WMAC_CONTROL) &= ~WMAC_QUIESCE;
}

bool esp32_radio_pause(void)
{
    WMAC_REG(ESP32_WMAC, WMAC_CONTROL) |= WMAC_QUIESCE;
    esp_rom_delay_us(32);
    return wait_for(WMAC_CONTROL, WMAC_BUSY, 0);
}

esp_err_t esp32_radio_init(void)
{
    esp_err_t result = adc2_wifi_acquire();
    if (result != ESP_OK) {
        return result;
    }
    esp_wifi_bt_power_domain_on();
    periph_module_enable(PERIPH_WIFI_MODULE);
    esp_phy_enable(PHY_MODEM_WIFI);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    phy_wifi_enable_set(1);
#endif
    periph_module_reset(PERIPH_WIFI_MODULE);
    coex_bt_high_prio();

    // RX stays disabled until the queue and interrupt handler are ready.
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) &= ~WMAC_RX_ENABLE;
    esp32_radio_resume();
    WMAC_REG(ESP32_WMAC, WMAC_READY) |= 2;
    if (!wait_for(WMAC_READY, 1, 1)) {
        return ESP_ERR_TIMEOUT;
    }
    wmac_configure(ESP32_WMAC);
    phy_disable_low_rate();
    return ESP_OK;
}

// Coalesce interrupts instead of losing RX/TX completions to a full ISR queue.
static void IRAM_ATTR mac_isr(void *arg)
{
    uint32_t cause = WMAC_REG(ESP32_WMAC, WMAC_IRQ_STATUS);
    if (cause) {
        WMAC_REG(ESP32_WMAC, WMAC_IRQ_CLEAR) = cause;
        BaseType_t wake = pdFALSE;
        xTaskNotifyFromISR((TaskHandle_t)arg, cause, eSetBits, &wake);
        if (wake) {
            portYIELD_FROM_ISR();
        }
    }
}

esp_err_t esp32_radio_enable_rx(intr_handle_t *interrupt)
{
    esp_err_t result = esp_intr_alloc(ETS_WIFI_MAC_INTR_SOURCE,
                                      ESP_INTR_FLAG_LEVEL1 | ESP_INTR_FLAG_IRAM,
                                      mac_isr, xTaskGetCurrentTaskHandle(), interrupt);
    if (result != ESP_OK) {
        return result;
    }
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_CLEAR) = UINT32_MAX;
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_ENABLE) = WMAC_IRQ_MASK;
    bb_wdt_int_enable(1);
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) |= WMAC_RX_ENABLE;
    return ESP_OK;
}

esp_err_t esp32_radio_tune(uint8_t primary, uint8_t secondary)
{
    if (!primary || primary > 13 ||
        (secondary && secondary != 1 && secondary != 3) ||
        (secondary == 1 && primary > 9) || (secondary == 3 && primary < 5)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!esp32_radio_pause()) {
        esp32_radio_resume();
        return ESP_ERR_TIMEOUT;
    }
    chip_v7_set_chan_nomac(ht_center(primary, secondary), ht_phy_mode(secondary));
    disable_wifi_agc();
    esp32_radio_resume();
    enable_wifi_agc();
    return ESP_OK;
}

esp_err_t esp32_radio_recycle(rx_queue_t *queue, unsigned count)
{
    if (rx_rearm(queue, count)) {
        WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)queue->head;
        return ESP_OK;
    }

    // The receiver can run off the old tail during the append. If it
    // did, restart at the first descriptor it has not yet consumed.
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) |= WMAC_RX_REFRESH;
    if (!wait_for(WMAC_RX_CONTROL, WMAC_RX_REFRESH, 0)) {
        return ESP_ERR_TIMEOUT;
    }
    if (WMAC_REG(ESP32_WMAC, WMAC_RX_NEXT) == WMAC_NO_NEXT) {
        mac_desc_t *next = rx_successor(queue, WMAC_REG(ESP32_WMAC, WMAC_RX_LAST));
        if (next) {
            WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = (uintptr_t)next;
        }
    }
    return ESP_OK;
}
