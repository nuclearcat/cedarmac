// SPDX-License-Identifier: MIT
// Use ESP-IDF's actual PM and PHY declarations with host implementations.
#include <assert.h>
#include <string.h>
#include "esp_phy_init.h"
#include "esp_pm.h"
#include "radio_phy.h"

static bool powered, receiving;
static unsigned starts, stops;

static int8_t tx_power;
static unsigned updates;
static int sensitivity;

void set_rx_sense(int value)
{
    assert(powered);
    sensitivity = value;
}

void phy_set_most_tpw(int8_t value)
{
    assert(powered && value >= 8 && value <= 4 * CONFIG_ESP_PHY_MAX_TX_POWER);
    ++updates;
    tx_power = value;
}

int8_t phy_get_most_tpw(void)
{
    assert(powered);
    return tx_power - 1;
}

static void limits(void)
{
    radio_phy_sense(-65);
    assert(sensitivity == -65);
    radio_phy_sense(-99);
    assert(sensitivity == -99);
    radio_phy_limit(0, 20);
    assert(!updates);
    radio_phy_limit(84, 30);
    assert(tx_power == 4 * CONFIG_ESP_PHY_MAX_TX_POWER && radio_phy_power() == tx_power - 1);
    radio_phy_limit(72, 9);
    assert(tx_power == 36);
    radio_phy_limit(0, 9);
    assert(tx_power == 36);
    radio_phy_limit(8, 20);
    assert(tx_power == 8);
    radio_phy_limit(0, 20);
    assert(updates == 5 && tx_power == 4 * CONFIG_ESP_PHY_MAX_TX_POWER);
    radio_phy_limit(0, 20);
    assert(updates == 5);
    puts("PASS  PHY readback, build and country caps, default power after a manual request");
}

#ifdef CONFIG_PM_ENABLE
static struct esp_pm_lock {
    bool allocated, held;
} clock_lock;
static bool fail_create, fail_acquire;
static unsigned acquisitions, releases;

#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
static struct esp_pm_lock sleep_lock;
static esp_pm_config_t config = {.min_freq_mhz = 40, .max_freq_mhz = 160};
static unsigned changes;
static bool fail_get, fail_lock_create, fail_lock_acquire, fail_configure;

esp_err_t esp_pm_get_configuration(void *out)
{
    assert(clock_lock.held);
    if (fail_get) {
        return ESP_ERR_INVALID_STATE;
    }
    *(esp_pm_config_t *)out = config;
    return ESP_OK;
}

esp_err_t esp_pm_configure(const void *in)
{
    const esp_pm_config_t *next = in;
    assert(clock_lock.held && sleep_lock.held);
    assert(next->min_freq_mhz == config.min_freq_mhz && next->max_freq_mhz == config.max_freq_mhz);
    assert(next->light_sleep_enable != config.light_sleep_enable);
    if (fail_configure) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    config = *next;
    ++changes;
    return ESP_OK;
}
#endif

esp_err_t esp_pm_lock_create(esp_pm_lock_type_t type, int arg, const char *name,
                             esp_pm_lock_handle_t *out)
{
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (type == ESP_PM_NO_LIGHT_SLEEP) {
        assert(!sleep_lock.allocated && clock_lock.held && !arg && !strcmp(name, "cedar-awake"));
        if (fail_lock_create) {
            return ESP_ERR_NO_MEM;
        }
        sleep_lock.allocated = true;
        *out = &sleep_lock;
        return ESP_OK;
    }
#endif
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
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (lock == &sleep_lock) {
        assert(lock->allocated && !lock->held && powered == clock_lock.held);
        if (fail_lock_acquire) {
            return ESP_ERR_INVALID_STATE;
        }
        lock->held = true;
        return ESP_OK;
    }
    assert(!sleep_lock.allocated || sleep_lock.held);
#endif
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
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (lock == &sleep_lock) {
        assert(lock->allocated && lock->held && powered == clock_lock.held);
        lock->held = false;
        return ESP_OK;
    }
#endif
    assert(lock == &clock_lock && lock->allocated && lock->held && !powered);
    lock->held = false;
    ++releases;
    return ESP_OK;
}

esp_err_t esp_pm_lock_delete(esp_pm_lock_handle_t lock)
{
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    if (lock == &sleep_lock) {
        assert(lock->allocated && !lock->held && clock_lock.held);
        lock->allocated = false;
        return ESP_OK;
    }
    assert(!sleep_lock.allocated);
#endif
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

#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
static void light_sleep_failures(void)
{
    bool *faults[] = {&fail_get, &fail_lock_create, &fail_lock_acquire, &fail_configure};
    esp_err_t errors[] = {ESP_ERR_INVALID_STATE, ESP_ERR_NO_MEM, ESP_ERR_INVALID_STATE, ESP_ERR_NOT_SUPPORTED};
    for (unsigned i = 0; i < sizeof(faults) / sizeof(*faults); ++i) {
        *faults[i] = true;
        assert(radio_phy_open() == errors[i]);
        *faults[i] = false;
        assert(!config.light_sleep_enable && !changes && !powered && !receiving);
        assert(!sleep_lock.allocated && !clock_lock.allocated && starts == stops);
    }
}

static void application_policy(void)
{
    unsigned before = changes;
    assert(!config.light_sleep_enable);
    config.light_sleep_enable = true;
    assert(radio_phy_open() == ESP_OK && sleep_lock.held);
    radio_phy_close();
    assert(config.light_sleep_enable && changes == before);
    config.light_sleep_enable = false;
    assert(radio_phy_open() == ESP_OK && config.light_sleep_enable);
    config.max_freq_mhz = 240;
    radio_phy_close();
    assert(config.light_sleep_enable && config.max_freq_mhz == 240 && changes == before + 1);
    config.light_sleep_enable = false;
    assert(radio_phy_open() == ESP_OK && config.light_sleep_enable);
    config.light_sleep_enable = false;
    radio_phy_close();
    assert(!config.light_sleep_enable && changes == before + 2 && !sleep_lock.allocated);
    puts("PASS  Automatic light sleep windows, failed startup and application PM policy");
}
#endif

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
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    light_sleep_failures();
#endif
    unsigned initial = starts;
    assert(radio_phy_open() == ESP_OK && powered);
    limits();
    radio_phy_close(); // Startup timeout before enabling the MAC interrupt.
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    assert(!config.light_sleep_enable && !sleep_lock.allocated && changes == 2);
#endif
    assert(radio_phy_open() == ESP_OK && powered);
#ifdef CONFIG_PM_ENABLE
    assert(radio_phy_open() == ESP_ERR_INVALID_STATE && clock_lock.held);
#endif
#ifdef CONFIG_CEDARMAC_MODEM_SLEEP
    for (unsigned i = 0; i < 10000; ++i) {
        assert(receiving);
        radio_phy_sleep();
        assert(!powered && !receiving);
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
        // Disconnected waits keep the CPU awake. Only associated waits
        // open a window in which neither driver lock is held.
        assert(config.light_sleep_enable && sleep_lock.held);
        if (i & 1) {
            radio_phy_allow_light_sleep(true);
            assert(!clock_lock.held && !sleep_lock.held);
            radio_phy_allow_light_sleep(false);
            assert(sleep_lock.held);
        }
#endif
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
    assert(starts == initial + 10002);
#else
    assert(starts == initial + 2);
#endif
    radio_phy_close();
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    application_policy();
#endif
    assert(!powered && stops == starts);
#ifdef CONFIG_PM_ENABLE
    assert(!clock_lock.allocated && !clock_lock.held);
    assert(acquisitions == starts && releases == stops);
    puts("PASS  APB lock covers active PHY, startup errors and retries balance");
#else
    puts("PASS  Fixed-clock PHY uses no power-management locks");
#endif
}
