// SPDX-License-Identifier: MIT
// Use ESP-IDF's actual PM and PHY declarations with host implementations.
#include <assert.h>
#include <string.h>
#include "esp_phy_init.h"
#include "esp_pm.h"
#include "radio_phy.h"

static bool powered, receiving;
static unsigned starts, stops;

#ifdef CONFIG_PM_ENABLE
static struct esp_pm_lock {
    bool allocated, held;
} clock_lock;
static bool fail_create, fail_acquire;
static unsigned acquisitions, releases;

esp_err_t esp_pm_lock_create(esp_pm_lock_type_t type, int arg, const char *name,
                             esp_pm_lock_handle_t *out)
{
    assert(type == ESP_PM_APB_FREQ_MAX && arg == 0 && !strcmp(name, "cedarmac"));
    assert(!clock_lock.allocated && !powered);
    if (fail_create) {
        return ESP_ERR_NO_MEM;
    }
    clock_lock.allocated = true;
    *out = &clock_lock;
    return ESP_OK;
}

esp_err_t esp_pm_lock_acquire(esp_pm_lock_handle_t lock)
{
    assert(lock == &clock_lock && lock->allocated && !lock->held && !powered);
    if (fail_acquire) {
        return ESP_ERR_INVALID_STATE;
    }
    lock->held = true;
    ++acquisitions;
    return ESP_OK;
}

esp_err_t esp_pm_lock_release(esp_pm_lock_handle_t lock)
{
    assert(lock == &clock_lock && lock->allocated && lock->held && !powered);
    lock->held = false;
    ++releases;
    return ESP_OK;
}

esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t lock)
{
    assert(lock == &clock_lock && lock->allocated && !lock->held && !powered);
    lock->allocated = false;
    return ESP_OK;
}
#endif

void esp_phy_enable(esp_phy_modem_t modem)
{
    assert(modem == PHY_MODEM_WIFI && !powered);
#ifdef CONFIG_PM_ENABLE
    assert(clock_lock.held);
#endif
    powered = true;
    ++starts;
}

#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
void phy_wifi_enable_set(uint8_t enable)
{
    assert(powered && enable == !receiving);
    receiving = enable;
}
#endif

void esp_phy_disable(esp_phy_modem_t modem)
{
    assert(modem == PHY_MODEM_WIFI && powered && !receiving);
#ifdef CONFIG_PM_ENABLE
    assert(clock_lock.held);
#endif
    powered = false;
    ++stops;
}

int main(void)
{
#ifdef CONFIG_PM_ENABLE
    fail_create = true;
    assert(radio_phy_open() == ESP_ERR_NO_MEM);
    fail_create = false;
    fail_acquire = true;
    assert(radio_phy_open() == ESP_ERR_INVALID_STATE);
    assert(!clock_lock.allocated && !starts);
    fail_acquire = false;
#endif
    assert(radio_phy_open() == ESP_OK && powered);
    radio_phy_close(); // Startup timeout before enabling the MAC interrupt.
    assert(radio_phy_open() == ESP_OK && powered);
#ifdef CONFIG_PM_ENABLE
    assert(radio_phy_open() == ESP_ERR_INVALID_STATE && clock_lock.held);
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    for (unsigned i = 0; i < 10000; ++i) {
        assert(receiving);
        radio_phy_sleep();
        assert(!powered && !receiving);
#ifdef CONFIG_PM_ENABLE
        assert(!clock_lock.held && acquisitions == releases);
        if (i == 0) {
            fail_acquire = true;
            assert(radio_phy_wake() == ESP_ERR_INVALID_STATE);
            assert(!powered && !clock_lock.held);
            fail_acquire = false;
        }
#endif
        assert(radio_phy_wake() == ESP_OK && powered);
    }
    assert(starts == 10002);
#else
    assert(starts == 2);
#endif
    radio_phy_close();
    assert(!powered && stops == starts);
#ifdef CONFIG_PM_ENABLE
    assert(!clock_lock.allocated && !clock_lock.held);
    assert(acquisitions == starts && releases == stops);
    puts("PASS  APB lock covers active PHY, startup errors and retries balance");
#else
    puts("PASS  Fixed-clock PHY uses no power-management locks");
#endif
}
