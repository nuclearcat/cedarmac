// SPDX-License-Identifier: MIT
#include "radio_phy.h"
#include "esp_phy_init.h"

// The ESP32-S2 libphy has no such entry point. On the ESP32-S3 and ESP32-C3
// it connects the baseband to the MAC, and nothing is received without it.
#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3) || \
    ((defined(CONFIG_CEDARMAC_MODEM_SLEEP) || defined(CONFIG_CEDARMAC_NOW_ONLY)) && \
     !defined(CONFIG_IDF_TARGET_ESP32S2))
#define WIFI_ENABLE_HINT
#endif

// These chips lose PHY registers whenever the radio powers down. ESP-IDF
// saves and restores them only while this memory is held. Without it the
// ESP32-C3 wakes about 50 dB less sensitive. Releasing it makes the next
// start on the ESP32-C3 initialize the PHY again.
#if defined(CONFIG_IDF_TARGET_ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32C3)
#include "esp_private/sleep_modem.h"
static void retention_open(void) { esp_phy_modem_init(SLEEP_MODEM_WIFI); }
static void retention_close(void) { esp_phy_modem_deinit(SLEEP_MODEM_WIFI); }
#else
static void retention_open(void) {}
static void retention_close(void) {}
#endif

#ifdef CONFIG_CEDARMAC_IDF_API
// Original ESP32 libphy entry points. The calibrated steps vary across
// chips and boots, so always read back the PHY's actual selection.
extern void phy_set_most_tpw(int8_t power);
extern int8_t phy_get_most_tpw(void);
extern void set_rx_sense(int dbm);

void radio_phy_sense(int8_t dbm)
{
    set_rx_sense(dbm);
}

int8_t radio_phy_power(void)
{
    return phy_get_most_tpw();
}

void radio_phy_limit(uint8_t requested, int8_t country_dbm)
{
    // libphy retains a manual cap across a PHY disable/enable cycle.
    // Leave the startup calibration intact until a lower ceiling or an
    // explicit API call requires changing it.
    static bool overridden;
#ifdef CONFIG_ESP_PHY_MAX_TX_POWER
    const int maximum = 4 * CONFIG_ESP_PHY_MAX_TX_POWER;
#else
    const int maximum = 80;
#endif
    int limit = country_dbm * 4;
    if (limit > maximum) {
        limit = maximum;
    }
    if (requested && requested < limit) {
        limit = requested;
    }
    bool manual = requested || limit < maximum;
    if (manual || overridden) {
        phy_set_most_tpw(limit);
    }
    overridden = manual;
}
#endif

#ifdef CONFIG_PM_ENABLE
#include "esp_pm.h"

// The original ESP32 shares the APB clock with its modem. The radio
// needs 80 MHz even between interrupts, while both CPU cores can idle.
static esp_pm_lock_handle_t apb;
#endif

#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
// The APB lock can also drop during disconnected scan backoff. Keep
// those waits eligible for DFS while restricting CPU sleep to the
// associated station's scheduled modem naps.
static esp_pm_lock_handle_t awake;
static esp_pm_config_t previous;

static esp_err_t light_sleep_open(void)
{
    esp_err_t err = esp_pm_get_configuration(&previous);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "cedar-awake", &awake);
    if (err != ESP_OK) {
        return err;
    }
    err = esp_pm_lock_acquire(awake);
    if (err == ESP_OK && !previous.light_sleep_enable) {
        esp_pm_config_t config = previous;
        config.light_sleep_enable = true;
        err = esp_pm_configure(&config);
        if (err != ESP_OK) {
            ESP_ERROR_CHECK(esp_pm_lock_release(awake));
        }
    }
    if (err != ESP_OK) {
        ESP_ERROR_CHECK(esp_pm_lock_delete(awake));
        awake = NULL;
    }
    return err;
}

static void light_sleep_close(void)
{
    // PM configuration is global. Preserve any new application policy.
    if (!previous.light_sleep_enable) {
        esp_pm_config_t current;
        ESP_ERROR_CHECK(esp_pm_get_configuration(&current));
        if (current.light_sleep_enable && current.min_freq_mhz == previous.min_freq_mhz &&
            current.max_freq_mhz == previous.max_freq_mhz) {
            ESP_ERROR_CHECK(esp_pm_configure(&previous));
        }
    }
    ESP_ERROR_CHECK(esp_pm_lock_release(awake));
    ESP_ERROR_CHECK(esp_pm_lock_delete(awake));
    awake = NULL;
}

void radio_phy_allow_light_sleep(bool allow)
{
    ESP_ERROR_CHECK(allow ? esp_pm_lock_release(awake) : esp_pm_lock_acquire(awake));
}
#endif

esp_err_t radio_phy_wake(void)
{
#ifdef CONFIG_PM_ENABLE
    esp_err_t err = esp_pm_lock_acquire(apb);
    if (err != ESP_OK) {
        return err;
    }
#endif
    esp_phy_enable(PHY_MODEM_WIFI);
#ifdef WIFI_ENABLE_HINT
    phy_wifi_enable_set(1);
#endif
    return ESP_OK;
}

void radio_phy_sleep(void)
{
#ifdef WIFI_ENABLE_HINT
    phy_wifi_enable_set(0);
#endif
    esp_phy_disable(PHY_MODEM_WIFI);
#ifdef CONFIG_PM_ENABLE
    ESP_ERROR_CHECK(esp_pm_lock_release(apb));
#endif
}

esp_err_t radio_phy_open(void)
{
#ifdef CONFIG_PM_ENABLE
    if (apb) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "cedarmac", &apb);
    if (err != ESP_OK) {
        return err;
    }
    retention_open();
    err = radio_phy_wake();
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (err == ESP_OK) {
        err = light_sleep_open();
        if (err != ESP_OK) {
            radio_phy_sleep();
        }
    }
#endif
    if (err != ESP_OK) {
        retention_close();
        ESP_ERROR_CHECK(esp_pm_lock_delete(apb));
        apb = NULL;
    }
    return err;
#else
    retention_open();
    return radio_phy_wake();
#endif
}

void radio_phy_close(void)
{
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    light_sleep_close();
#endif
    radio_phy_sleep();
    retention_close();
#ifdef CONFIG_PM_ENABLE
    ESP_ERROR_CHECK(esp_pm_lock_delete(apb));
    apb = NULL;
#endif
}
