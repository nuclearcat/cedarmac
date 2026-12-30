// SPDX-License-Identifier: MIT
#include <inttypes.h>
#include "esp32_radio.h"
#include "ht.h"
#include "radio_phy.h"
#ifdef CONFIG_CEDARMAC_RX_INFO
#include "rx_info.h"
#endif
#ifdef CONFIG_CEDARMAC_CSI
#include "csi.h"
#endif

#include "esp_log.h"
#include "esp_phy_init.h"
#include "esp_private/adc_share_hw_ctrl.h"
#include "esp_private/periph_ctrl.h"
#include "esp_private/phy.h"
#include "esp_private/wifi.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/clk_gate_ll.h"
#include "soc/interrupts.h"

// IDF's PHY can optionally notify the MAC of a timer correction after
// sleep. All station and wake deadlines here already use esp_timer.
wifi_mac_time_update_cb_t s_wifi_mac_time_update_cb = NULL;

#ifdef WMAC_LAYOUT_S3
// ESP32-S3 and ESP32-C3 entry points absent from the public IDF headers.
extern int phy_change_channel(uint16_t mhz, int reserved, int offset, int8_t side);
extern void phy_disable_low_rate(void);
extern void noise_check_loop(int enable, int update);
extern int read_hw_noisefloor(void);

static void tune(uint8_t center, uint8_t side)
{
    phy_change_channel(center == 14 ? 2484 : 2407 + 5 * center, 1, 0, side);
}

// As on the ESP32-S2, ESP-IDF's PHY component tracks power by itself. Its
// driver also leaves the gain control to the channel change.
static void disable_wifi_agc(void) {}
static void enable_wifi_agc(void) {}
static void bb_wdt_int_enable(uint8_t enable) { (void)enable; }
static void bb_wdt_timeout_clear(void) {}
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
// ESP32-S2 libphy and ROM entry points absent from the public IDF headers.
extern int phy_change_channel(uint16_t mhz, int reserved, int offset, int8_t side);
extern void disable_wifi_agc(void);
extern void enable_wifi_agc(void);
extern void noise_check_loop(int enable, int update);
extern int rom_read_hw_noisefloor(void);

static void tune(uint8_t center, uint8_t side)
{
    phy_change_channel(center == 14 ? 2484 : 2407 + 5 * center, 1, 0, side);
}

// This chip's PHY has no baseband watchdog or low-rate switch. ESP-IDF's
// PHY component tracks power and the PLL from its own timer.
static int read_hw_noisefloor(void) { return rom_read_hw_noisefloor(); }
static void phy_disable_low_rate(void) {}
static void bb_wdt_int_enable(uint8_t enable) { (void)enable; }
static void bb_wdt_timeout_clear(void) {}
#else
// Classic ESP32 libphy entry points absent from the public IDF headers.
extern void chip_v7_set_chan_nomac(uint8_t center, uint8_t side);
extern void disable_wifi_agc(void);
extern void enable_wifi_agc(void);
extern void phy_disable_low_rate(void);
extern void bb_wdt_int_enable(uint8_t enable);
extern void bb_wdt_timeout_clear(void);
extern void tx_pwctrl_background(int enable, int update);
extern void noise_check_loop(int enable, int update);
extern int read_hw_noisefloor(void);

static void tune(uint8_t center, uint8_t side)
{
    chip_v7_set_chan_nomac(center, side);
}
#endif

_Static_assert((WMAC_IRQ_MASK & (WMAC_IRQ_BB_WATCHDOG | WMAC_IRQ_DMA_FAULT)) ==
               (WMAC_IRQ_BB_WATCHDOG | WMAC_IRQ_DMA_FAULT), "PHY interrupts must be enabled");

bool esp32_radio_wait(unsigned offset, uint32_t mask, uint32_t expected)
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
    return esp32_radio_wait(WMAC_CONTROL, WMAC_BUSY, 0);
}

static void reset_mac(void)
{
    periph_module_reset(PERIPH_WIFI_MODULE);
#ifdef WMAC_LAYOUT_ESP32
    // Gating the Wi-Fi clock just after reset can stall an active
    // Classic link. Restore Bluetooth priority first, as at startup.
    coex_bt_high_prio();
#endif
}

static void release_module(void)
{
    // Match IDF's Wi-Fi-specific clock gate. The generic module disable
    // leaves WIFIMAC_RST asserted, stalling an active ESP32 BLE link.
    // wifi_module_disable() itself is built only with the stock driver.
    PERIPH_RCC_RELEASE_ATOMIC(PERIPH_WIFI_MODULE, refs) {
        if (!refs) {
            periph_ll_wifi_module_disable_clk_set_rst();
        }
    }
    esp_wifi_bt_power_domain_off();
    ESP_ERROR_CHECK(adc2_wifi_release());
}

esp_err_t esp32_radio_init(void)
{
    esp_err_t result = adc2_wifi_acquire();
    if (result != ESP_OK) {
        return result;
    }
    esp_wifi_bt_power_domain_on();
    PERIPH_RCC_ACQUIRE_ATOMIC(PERIPH_WIFI_MODULE, refs) {
        if (!refs) {
            periph_ll_wifi_module_enable_clk_clear_rst();
        }
    }
    result = radio_phy_open();
    if (result != ESP_OK) {
        release_module();
        return result;
    }
    reset_mac();

    // RX stays disabled until the queue and interrupt handler are ready.
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) &= ~WMAC_RX_ENABLE;
    esp32_radio_resume();
    WMAC_REG(ESP32_WMAC, WMAC_READY) |= 2;
    if (!esp32_radio_wait(WMAC_READY, 1, 1)) {
        radio_phy_close();
        release_module();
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
        radio_phy_close();
        release_module();
        return result;
    }
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_CLEAR) = UINT32_MAX;
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_ENABLE) = WMAC_IRQ_MASK;
    bb_wdt_int_enable(1);
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) |= WMAC_RX_ENABLE;
    return ESP_OK;
}

esp_err_t esp32_radio_close(intr_handle_t interrupt)
{
    esp_err_t result = ESP_OK;
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_ENABLE) = 0;
    if (interrupt) {
        bb_wdt_int_enable(0);
        result = esp_intr_free(interrupt);
    }
    WMAC_REG(ESP32_WMAC, WMAC_RX_CONTROL) &= ~WMAC_RX_ENABLE;
    if (!esp32_radio_pause() && result == ESP_OK) {
        result = ESP_ERR_TIMEOUT;
    }
    WMAC_REG(ESP32_WMAC, WMAC_RX_BASE) = 0;
    WMAC_REG(ESP32_WMAC, WMAC_IRQ_CLEAR) = UINT32_MAX;
    reset_mac();
    radio_phy_close();
    release_module();
    return result;
}

void esp32_radio_handle_irq(uint32_t cause)
{
    if (cause & WMAC_IRQ_BB_WATCHDOG) {
        bb_wdt_timeout_clear();
    }
    if (cause & WMAC_IRQ_DMA_FAULT) {
        ESP_LOGW("cedarmac-radio", "DMA error flags %08" PRIx32, cause);
    }
}

bool esp32_radio_tx_complete(void)
{
#ifndef WMAC_LAYOUT_ESP32
    return false;
#else
    // Match the measured ESP32 PHY cadence even if several DMA slots
    // completed together. Keep this independent of wrapping TX statistics.
    enum { CHECK_INTERVAL = 5 };
    static unsigned remaining = CHECK_INTERVAL;
    if (--remaining) {
        return false;
    }
    remaining = CHECK_INTERVAL;
    tx_pwctrl_background(1, 0);
    return true;
#endif
}

static int sample_noise(void)
{
    int value = (read_hw_noisefloor() + 2) >> 2;
#ifdef CONFIG_CEDARMAC_RX_INFO
    rx_info_set_noise(value);
#endif
    return value;
}

void esp32_radio_check_noise(int *floor_dbm)
{
    noise_check_loop(1, 1);
#ifndef CONFIG_CEDARMAC_RX_INFO
    if (!floor_dbm) {
        return;
    }
#endif
    int value = sample_noise();
    if (floor_dbm) {
        *floor_dbm = value;
    }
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
    tune(ht_center(primary, secondary), ht_phy_mode(secondary));
    disable_wifi_agc();
    esp32_radio_resume();
    enable_wifi_agc();
#ifdef CONFIG_CEDARMAC_CSI
    csi_retune();
#endif
#ifdef CONFIG_CEDARMAC_RX_INFO
    sample_noise();
#endif
    return ESP_OK;
}
