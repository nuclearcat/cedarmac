// SPDX-License-Identifier: MIT
// CedarMAC hardware test with a synthetic profile. All scans are passive.
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_now.h"
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
#include "esp_pm.h"
#endif
#include "esp_private/adc_share_hw_ctrl.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "../main/m5stickc.h"
#endif

enum { STARTED = 1, STOPPED = 2, CANCELLED = 4, RESTORED = 8, WINDOW = 16, CYCLES = 12 };
static EventGroupHandle_t events;

static void check(bool ok)
{
    ESP_ERROR_CHECK(ok ? ESP_OK : ESP_FAIL);
}

static void wait_for(unsigned bit)
{
    check(xEventGroupWaitBits(events, bit, pdTRUE, pdTRUE, pdMS_TO_TICKS(3000)) & bit);
}

// The default event loop must be able to call the synchronous API.
static void on_event(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_STA_START) {
        wifi_mode_t mode;
        ESP_ERROR_CHECK(esp_wifi_get_mode(&mode));
        check(mode == WIFI_MODE_STA);
        xEventGroupSetBits(events, STARTED);
    } else if (id == WIFI_EVENT_SCAN_DONE) {
        const wifi_event_sta_scan_done_t *done = data;
        uint16_t count;
        ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&count));
        check(!done->status && done->number == count);
        ESP_ERROR_CHECK(esp_wifi_clear_ap_list());
        ESP_ERROR_CHECK(esp_wifi_stop());
    } else if (id == WIFI_EVENT_STA_STOP) {
        xEventGroupSetBits(events, STOPPED);
    } else if (id == WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START) {
        xEventGroupSetBits(events, WINDOW);
    }
}

static void cancel(void *stop)
{
    for (unsigned i = 0; i < 50; ++i) {
        uint16_t count;
        if (esp_wifi_scan_get_ap_num(&count) == ESP_ERR_WIFI_STATE) {
            ESP_ERROR_CHECK(stop ? esp_wifi_stop() : esp_wifi_scan_stop());
            xEventGroupSetBits(events, CANCELLED);
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(1);
    }
    ESP_ERROR_CHECK(ESP_ERR_TIMEOUT);
}

static void reset_profiles(void *arg)
{
    // On the original ESP32 key derivation takes longer than a few
    // ticks. Allow the caller to enter esp_wifi_set_config first.
    vTaskDelay(3);
    ESP_ERROR_CHECK(esp_wifi_restore());
    xEventGroupSetBits(events, RESTORED);
    vTaskDelete(NULL);
}

static void profile_reset(void)
{
    // Wi-Fi stays stopped. This profile is never used on air.
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t profile = {.sta.ssid = "unused"};
    memset(profile.sta.password, 'x', 12);
    check(xTaskCreate(reset_profiles, "restore", 3072, NULL, 4, NULL) == pdPASS);
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &profile);
    check(err == ESP_OK || err == ESP_ERR_WIFI_STATE);
    wait_for(RESTORED);
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &profile));
    check(!profile.sta.ssid[0] && !profile.sta.password[0]);
    ESP_ERROR_CHECK(esp_wifi_deinit());
}

static void exercise(unsigned iteration)
{
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    esp_pm_config_t before, current;
    ESP_ERROR_CHECK(esp_pm_get_configuration(&before));
    // Alternate between driver-enabled sleep and an existing app policy.
    before.light_sleep_enable = iteration % 2;
    ESP_ERROR_CHECK(esp_pm_configure(&before));
#endif
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    wifi_country_t country;
    if (iteration & 1) {
        cfg.sta_disconnected_pm = false;
    }
    int8_t power;
    check(esp_wifi_get_country(&country) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_get_max_tx_power(&power) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_config_11b_rate(WIFI_IF_STA, true) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_connectionless_module_set_wake_interval(100) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_set_dynamic_cs(true) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_ftm_initiate_session(NULL) == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_disable_pmf_config(WIFI_IF_STA) == ESP_ERR_WIFI_NOT_INIT);
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    check(esp_wifi_set_dynamic_cs(true) == ESP_ERR_WIFI_NOT_STARTED);
    check(esp_wifi_ftm_end_session() == ESP_ERR_WIFI_NOT_STARTED);
    check(esp_wifi_disable_pmf_config(WIFI_IF_MAX) == ESP_ERR_WIFI_IF);
    ESP_ERROR_CHECK(esp_wifi_disable_pmf_config(WIFI_IF_STA));
    ESP_ERROR_CHECK(esp_wifi_disable_pmf_config(WIFI_IF_AP));
    ESP_ERROR_CHECK(esp_wifi_connectionless_module_set_wake_interval(100));
    ESP_ERROR_CHECK(esp_wifi_get_country(&country));
    check(esp_wifi_set_max_tx_power(40) == ESP_ERR_WIFI_NOT_STARTED);
    check(esp_wifi_get_max_tx_power(&power) == ESP_ERR_WIFI_NOT_STARTED);
    check(country.schan == 1 && country.nchan == 11 && !memcmp(country.cc, "01 ", 3));
    check(esp_wifi_set_country_code("ZZ", true) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_wifi_set_country_code("DEI", false));
    char code[4] = {0, 0, 0, '?'};
    ESP_ERROR_CHECK(esp_wifi_get_country_code(code));
    check(!memcmp(code, "DEI?", 4));
    ESP_ERROR_CHECK(esp_wifi_get_country(&country));
    check(country.nchan == 13 && country.policy == WIFI_COUNTRY_POLICY_MANUAL);
    country.schan = 6;
    country.nchan = 1;
    ESP_ERROR_CHECK(esp_wifi_set_country(&country));
    check(esp_wifi_config_11b_rate(WIFI_IF_MAX, true) == ESP_ERR_WIFI_IF);
    ESP_ERROR_CHECK(esp_wifi_config_11b_rate(WIFI_IF_STA, iteration & 1));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    wait_for(STARTED);
    wait_for(WINDOW);
    ESP_ERROR_CHECK(esp_wifi_set_dynamic_cs(true));
    ESP_ERROR_CHECK(esp_wifi_set_dynamic_cs(false));
    wifi_ftm_initiator_cfg_t ranging = {.channel = 6};
    wifi_ftm_report_entry_t report;
    memset(&report, 0x42, sizeof(report));
    check(esp_wifi_ftm_initiate_session(&ranging) == ESP_ERR_NOT_SUPPORTED);
    check(esp_wifi_ftm_initiate_session(NULL) == ESP_ERR_INVALID_ARG);
    check(esp_wifi_ftm_resp_set_offset(-1) == ESP_ERR_NOT_SUPPORTED);
    check(esp_wifi_ftm_get_report(NULL, 0) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_wifi_ftm_get_report(&report, 1));
    for (unsigned i = 0; i < sizeof(report); ++i) {
        check(((uint8_t *)&report)[i] == 0x42);
    }
    ESP_ERROR_CHECK(esp_wifi_ftm_end_session());
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    ESP_ERROR_CHECK(esp_pm_get_configuration(&current));
    check(current.light_sleep_enable && current.min_freq_mhz == before.min_freq_mhz &&
          current.max_freq_mhz == before.max_freq_mhz);
#endif
    uint8_t primary;
    wifi_second_chan_t secondary;
    ESP_ERROR_CHECK(esp_wifi_get_channel(&primary, &secondary));
    check(primary == 6 && secondary == WIFI_SECOND_CHAN_NONE);
    check(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_wifi_set_country_code("01", true));
    ESP_ERROR_CHECK(esp_wifi_get_country(&country));
    check(country.nchan == 11 && country.policy == WIFI_COUNTRY_POLICY_AUTO);
    check(esp_wifi_get_max_tx_power(NULL) == ESP_ERR_INVALID_ARG);
    check(esp_wifi_set_max_tx_power(7) == ESP_ERR_INVALID_ARG);
    check(esp_wifi_set_max_tx_power(85) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&power));
    check(power >= 28 && power <= 80);
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(84));
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&power));
    check(power >= 28 && power <= 80);
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(8));
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&power));
    check(power <= 8);
    ESP_ERROR_CHECK(esp_wifi_set_channel(1, WIFI_SECOND_CHAN_NONE));
    ESP_ERROR_CHECK(esp_wifi_set_channel(6, WIFI_SECOND_CHAN_NONE));
    int8_t limited;
    ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&limited));
    check(limited == power);
    check(esp_wifi_config_11b_rate(WIFI_IF_STA, false) == ESP_ERR_WIFI_NOT_STOPPED);
#ifdef CONFIG_IDF_TARGET_ESP32 // ESP-IDF takes no ADC2 lock on the ESP32-S2
    check(adc_lock_try_acquire(ADC_UNIT_2) == ESP_ERR_TIMEOUT);
#endif
    ESP_ERROR_CHECK(esp_wifi_force_wakeup_acquire());
    check(esp_wifi_stop() == ESP_ERR_WIFI_STATE);
    ESP_ERROR_CHECK(esp_wifi_force_wakeup_release());
    check(esp_now_set_wake_window(20) == ESP_ERR_ESPNOW_NOT_INIT);
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_set_wake_window(20));
    xEventGroupClearBits(events, WINDOW);
    wait_for(WINDOW);
    wait_for(WINDOW);
    check(esp_wifi_stop() == ESP_ERR_WIFI_STATE);
    // The next window may be over a minute away. Shutdown must wake
    // the radio task without waiting for that timer to expire.
    ESP_ERROR_CHECK(esp_wifi_connectionless_module_set_wake_interval(UINT16_MAX));
    vTaskDelay(pdMS_TO_TICKS(50));
    ESP_ERROR_CHECK(esp_wifi_force_wakeup_acquire());
    ESP_ERROR_CHECK(esp_wifi_force_wakeup_release());
    ESP_ERROR_CHECK(esp_now_deinit());
    ESP_ERROR_CHECK(esp_wifi_connectionless_module_set_wake_interval(0));
    vTaskDelay(pdMS_TO_TICKS(20));
    xEventGroupClearBits(events, WINDOW);
    check(!(xEventGroupWaitBits(events, WINDOW, pdTRUE, pdTRUE, pdMS_TO_TICKS(130)) & WINDOW));

    wifi_scan_config_t scan = {.channel = 6, .scan_type = WIFI_SCAN_TYPE_PASSIVE,
                               .scan_time.passive = 1000};
    bool stop = iteration % 2;
    check(xTaskCreate(cancel, "cancel", 3072, stop ? &events : NULL, 4, NULL) == pdPASS);
    check(esp_wifi_scan_start(&scan, true) ==
          (stop ? ESP_ERR_WIFI_NOT_STARTED : ESP_ERR_WIFI_STATE));
    wait_for(CANCELLED);
    if (stop) {
        wait_for(STOPPED);
        ESP_ERROR_CHECK(esp_wifi_config_11b_rate(WIFI_IF_STA, false));
        ESP_ERROR_CHECK(esp_wifi_start());
        wait_for(STARTED);
        ESP_ERROR_CHECK(esp_wifi_get_max_tx_power(&limited));
        check(limited == power);
    }
    scan.scan_time.passive = 150;
    ESP_ERROR_CHECK(esp_wifi_scan_start(&scan, false));
    wait_for(STOPPED);
#ifdef CONFIG_CEDARMAC_LIGHT_SLEEP
    ESP_ERROR_CHECK(esp_pm_get_configuration(&current));
    check(current.light_sleep_enable == before.light_sleep_enable &&
          current.min_freq_mhz == before.min_freq_mhz && current.max_freq_mhz == before.max_freq_mhz);
#endif
    ESP_ERROR_CHECK(adc_lock_try_acquire(ADC_UNIT_2));
    ESP_ERROR_CHECK(adc_lock_release(ADC_UNIT_2));
    ESP_ERROR_CHECK(esp_wifi_deinit());
    check(esp_wifi_start() == ESP_ERR_WIFI_NOT_INIT);
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    check(events != NULL);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.privacy_enhancements = true;
    check(esp_wifi_init(&cfg) == ESP_ERR_NOT_SUPPORTED);
    cfg.privacy_enhancements = false;
    cfg.dynamic_tx_buf_num = 4;
    check(esp_wifi_init(&cfg) == ESP_ERR_NOT_SUPPORTED);
    profile_reset();

    // Implicit netifs belong to the driver. Give both idle tasks time to
    // collect deleted tasks before comparing the steady-state snapshots.
    size_t heap = 0;
    unsigned tasks = 0;
    for (unsigned i = 0; i < CYCLES; ++i) {
        exercise(i);
        vTaskDelay(pdMS_TO_TICKS(100));
        check(heap_caps_check_integrity_all(true));
        size_t free = heap_caps_get_free_size(MALLOC_CAP_8BIT);
        unsigned count = uxTaskGetNumberOfTasks();
        printf("LIFE CHECK %u %u %u\n", i + 1, (unsigned)free, count);
        if (i == 1) {
            heap = free;
            tasks = count;
        } else if (i > 1) {
            check(count == tasks && free >= heap);
        }
    }
    puts("LIFE PASS");
}
