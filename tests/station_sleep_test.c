// SPDX-License-Identifier: MIT
// Verify sleep transitions without touching real RTC memory or timers.
#include "station_sleep.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>

static jmp_buf boot;
static esp_err_t arm, stop, start, sleep_result;
static bool timer, running, deep;
static uint32_t causes;
static uint8_t channel = 6;
static wifi_country_t policy = {.schan = 1, .nchan = 11};
static wifi_mode_t mode = WIFI_MODE_STA;

esp_err_t esp_wifi_get_mode(wifi_mode_t *value)
{
    *value = mode;
    return ESP_OK;
}

esp_err_t esp_wifi_get_country(wifi_country_t *country)
{
    *country = policy;
    return ESP_OK;
}

esp_err_t esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    ap->primary = channel;
    return running ? ESP_OK : ESP_ERR_WIFI_NOT_CONNECT;
}

esp_err_t esp_wifi_stop(void)
{
    assert(timer && running);
    running = stop != ESP_OK;
    return stop;
}

esp_err_t esp_wifi_start(void)
{
    assert(!timer && !running);
    running = start == ESP_OK;
    return start;
}

esp_err_t esp_sleep_enable_timer_wakeup(uint64_t duration)
{
    assert(duration == 1500000 && !timer);
    timer = arm == ESP_OK;
    return arm;
}

esp_err_t esp_sleep_disable_wakeup_source(esp_sleep_source_t source)
{
    assert(source == ESP_SLEEP_WAKEUP_TIMER && timer);
    timer = false;
    return ESP_OK;
}

esp_err_t esp_light_sleep_start(void)
{
    assert(timer && !running);
    return sleep_result;
}

void esp_deep_sleep_start(void)
{
    assert(timer && !running);
    timer = false;
    longjmp(boot, 1);
}

uint32_t esp_sleep_get_wakeup_causes(void)
{
    return causes;
}

esp_reset_reason_t esp_reset_reason(void)
{
    return deep ? ESP_RST_DEEPSLEEP : ESP_RST_POWERON;
}

static void reboot(void)
{
    running = true;
    if (!setjmp(boot)) {
        station_deep_sleep(1500000);
        assert(false);
    }
    assert(!running && !timer);
}

int main(void)
{
    assert(!station_wake_channel());
    assert(station_light_sleep(0) == ESP_ERR_INVALID_ARG);
    assert(station_deep_sleep(1500000) == ESP_ERR_WIFI_NOT_CONNECT && !timer);
    running = true;
    mode = WIFI_MODE_APSTA;
    assert(station_light_sleep(1500000) == ESP_ERR_WIFI_MODE && !timer);
    mode = WIFI_MODE_STA;
    arm = ESP_ERR_INVALID_ARG;
    assert(station_light_sleep(1500000) == arm && !timer && running);
    arm = ESP_OK;
    stop = ESP_ERR_WIFI_STATE;
    assert(station_deep_sleep(1500000) == stop && running && !timer);
    stop = ESP_OK;
    sleep_result = ESP_FAIL;
    assert(station_light_sleep(1500000) == ESP_FAIL && running && !timer);
    sleep_result = ESP_OK;
    assert(station_light_sleep(1500000) == ESP_ERR_INVALID_STATE && running && !timer);
    causes = 1u << ESP_SLEEP_WAKEUP_TIMER;
    assert(station_light_sleep(1500000) == ESP_OK && running && !timer);
    start = ESP_ERR_NO_MEM;
    assert(station_light_sleep(1500000) == start && !running && !timer);
    puts("PASS  Manual sleep restarts Wi-Fi after rejected sleep and cleans up failed transitions");

    reboot();
    assert(!station_wake_channel());
    deep = true;
    reboot();
    assert(station_wake_channel() == 6 && !station_wake_channel());
    reboot();
    causes = 0;
    assert(!station_wake_channel());
    causes = 1u << ESP_SLEEP_WAKEUP_TIMER;
    channel = 13;
    reboot();
    assert(!station_wake_channel());
    policy.nchan = 13;
    reboot();
    assert(station_wake_channel() == 13);
    puts("PASS  Deep sleep consumes a permitted channel once after a timer reset");
}
