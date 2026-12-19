// SPDX-License-Identifier: MIT
#include "radio_phy.h"
#include "esp_phy_init.h"

#ifdef CONFIG_CEDARMAC_IDF_API
// Original ESP32 libphy entry points. The calibrated steps vary across
// chips and boots, so always read back the PHY's actual selection.
extern void phy_set_most_tpw(int8_t power);
extern int8_t phy_get_most_tpw(void);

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

esp_err_t radio_phy_wake(void)
{
#ifdef CONFIG_PM_ENABLE
    esp_err_t err = esp_pm_lock_acquire(apb);
    if (err != ESP_OK) {
        return err;
    }
#endif
    esp_phy_enable(PHY_MODEM_WIFI);
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    phy_wifi_enable_set(1);
#endif
    return ESP_OK;
}

void radio_phy_sleep(void)
{
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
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
    err = radio_phy_wake();
    if (err != ESP_OK) {
        ESP_ERROR_CHECK(esp_pm_lock_delete(apb));
        apb = NULL;
    }
    return err;
#else
    return radio_phy_wake();
#endif
}

void radio_phy_close(void)
{
    radio_phy_sleep();
#ifdef CONFIG_PM_ENABLE
    ESP_ERROR_CHECK(esp_pm_lock_delete(apb));
    apb = NULL;
#endif
}
