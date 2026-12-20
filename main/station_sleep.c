// SPDX-License-Identifier: MIT
// Shared by CedarMAC and the ESP-IDF reference test application.
#include "station_sleep.h"
#include "esp_sleep.h"
#include "esp_system.h"

// A channel preference is sufficient. No password, key, AP address or
// network identifier is retained by this example across a deep sleep.
static RTC_DATA_ATTR uint32_t hint;
enum { CHANNEL_TAG = 0x534c0000 };

static bool timer_woke(void)
{
    return (esp_sleep_get_wakeup_causes() & (1u << ESP_SLEEP_WAKEUP_TIMER)) != 0;
}

uint8_t station_wake_channel(void)
{
    uint32_t saved = hint;
    hint = 0;
    uint8_t channel = saved;
    wifi_country_t country;
    if (esp_reset_reason() != ESP_RST_DEEPSLEEP || !timer_woke() ||
        !channel || channel > 13 || saved != (CHANNEL_TAG | ((channel ^ 255u) << 8) | channel) ||
        esp_wifi_get_country(&country) != ESP_OK || channel < country.schan ||
        channel >= country.schan + country.nchan) {
        return 0;
    }
    return channel;
}

static esp_err_t prepare(uint64_t duration_us, uint8_t *channel)
{
    if (!duration_us) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_mode_t mode;
    esp_err_t err = esp_wifi_get_mode(&mode);
    if (err != ESP_OK || mode != WIFI_MODE_STA) {
        return err != ESP_OK ? err : ESP_ERR_WIFI_MODE;
    }
    wifi_ap_record_t ap;
    err = esp_wifi_sta_get_ap_info(&ap);
    if (err != ESP_OK) {
        return err;
    }
    *channel = ap.primary;
    err = esp_sleep_enable_timer_wakeup(duration_us);
    if (err == ESP_OK) {
        err = esp_wifi_stop();
        if (err != ESP_OK) {
            esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
        }
    }
    return err;
}

esp_err_t station_light_sleep(uint64_t duration_us)
{
    uint8_t channel;
    esp_err_t err = prepare(duration_us, &channel);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_light_sleep_start();
    if (err == ESP_OK && !timer_woke()) {
        err = ESP_ERR_INVALID_STATE;
    }
    // Restart even when the hardware rejects sleep or another source wakes us.
    esp_err_t cleared = esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
    esp_err_t started = esp_wifi_start();
    if (started != ESP_OK) {
        return started;
    }
    return err == ESP_OK ? cleared : err;
}

esp_err_t station_deep_sleep(uint64_t duration_us)
{
    uint8_t channel;
    esp_err_t err = prepare(duration_us, &channel);
    if (err != ESP_OK) {
        return err;
    }
    hint = CHANNEL_TAG | ((channel ^ 255u) << 8) | channel;
    esp_deep_sleep_start();
}
