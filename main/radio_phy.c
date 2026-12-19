// SPDX-License-Identifier: MIT
#include "radio_phy.h"
#include "esp_phy_init.h"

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
