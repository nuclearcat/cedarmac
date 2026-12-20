// SPDX-License-Identifier: MIT
// Link the station command dispatcher without AP, ESP-NOW or auxiliary TX mocks.
#include "idf_driver.h"
#include "radio_phy.h"
#include "rx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned events[WIFI_EVENT_MAX], channel, probes;
static int64_t clock_us;

int64_t idf_clock_us(void) { return clock_us; }
esp_err_t idf_radio_start(uint8_t first) { assert(first == idf.home); return ESP_OK; }
esp_err_t idf_radio_stop(void) { return ESP_OK; }
esp_err_t idf_radio_tune(uint8_t ch) { channel = ch; return ESP_OK; }
esp_err_t idf_radio_country(const wifi_country_t *country) { assert(country); return ESP_OK; }
void idf_radio_inactive(wifi_interface_t role, unsigned seconds) { assert(!role && seconds); }
void idf_radio_stats(idf_stats_t *s) { s->rx_pool = RX_POOL; }
esp_err_t idf_radio_join(const idf_seen_t *target) { (void)target; return ESP_OK; }
void idf_radio_leave(void) {}
bool idf_radio_rrm(bool request) { return request; }
bool idf_radio_btm(const idf_btm_query_t *q) { return q != NULL; }
bool idf_radio_roam(const uint8_t *target, uint8_t ch) { return target && ch; }
void radio_phy_sense(int8_t dbm) { (void)dbm; }
void radio_phy_limit(uint8_t power, int8_t limit) { assert(power && limit); }
int8_t radio_phy_power(void) { return 60; }

esp_err_t idf_read_mac(wifi_interface_t role, uint8_t mac[6])
{
    memcpy(mac, (const uint8_t[]){2, 1, 2, 3, 4, role}, 6);
    return ESP_OK;
}

void idf_event(wifi_event_t event, const void *data, size_t len)
{
    assert(event < WIFI_EVENT_MAX && (data || !len));
    ++events[event];
}

bool idf_probe(const uint8_t *frame, size_t len)
{
    assert(frame && len > 24);
    ++probes;
    return true;
}

void idf_scan_signal(void *waiter, esp_err_t result)
{
    assert(!waiter && result == ESP_OK);
}

#define call(code, ...) idf_dispatch(&(idf_command_t){.op = (code), __VA_ARGS__})

int main(void)
{
    static const wifi_init_config_t settings = WIFI_INIT_CONFIG_DEFAULT();
    assert(settings.magic == WIFI_INIT_CONFIG_MAGIC && settings.static_rx_buf_num == RX_POOL);
    assert(!settings.csi_enable && !settings.espnow_max_encrypt_num);
    assert(call(IDF_INIT, .input = &settings) == ESP_OK);
    assert(!settings.nvs_enable);
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_RAM) == ESP_OK);
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_FLASH) == ESP_ERR_NOT_SUPPORTED);
    assert(idf_station() && !idf_ap() && sizeof(idf.profiles) == sizeof(idf_profile_t));
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_NULL) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_AP) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);

#ifdef CONFIG_CEDARMAC_IDF_PREFER_HT40
    wifi_bandwidth_t width;
    wifi_country_t one = {.cc = "US", .schan = 6, .nchan = 1, .policy = WIFI_COUNTRY_POLICY_MANUAL};
    const unsigned bg = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G;
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW40);
    assert(call(IDF_GET_WIDTH, .role = WIFI_IF_AP, .out = &width) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_COUNTRY, .input = &one) == ESP_OK);
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW20);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_OK);
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW40);
    assert(call(IDF_SET_PROTOCOL, .value = bg) == ESP_OK);
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW20);
    assert(call(IDF_SET_WIDTH, .value = WIFI_BW20) == ESP_OK);
    assert(call(IDF_SET_PROTOCOL, .value = bg | WIFI_PROTOCOL_11N) == ESP_OK);
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW20);
    assert(call(IDF_RESTORE) == ESP_OK);
    assert(call(IDF_GET_WIDTH, .out = &width) == ESP_OK && width == WIFI_BW40);
    puts("PASS  Station HT40 preference respects channel plans, protocol and explicit HT20");
#endif

    wifi_config_t config = {.sta = {.ssid = "station", .channel = 6}};
    idf_profile_t profile;
    assert(idf_profile_prepare(WIFI_IF_AP, &config, &profile) == ESP_ERR_WIFI_MODE);
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .input = &profile, .profile_generation = idf_profile_generation()) == ESP_OK);
    idf_profile_clear(&profile);
    assert(call(IDF_GET_CONFIG, .role = WIFI_IF_AP, .out = &config) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_SET_CONFIG, .role = WIFI_IF_AP) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_GET_MAC, .role = WIFI_IF_AP) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_GET_PROTOCOL, .role = WIFI_IF_MAX) == ESP_ERR_WIFI_IF);
    assert(!strcmp(idf.profiles[0].ssid, "station"));
    puts("PASS  Station-only default config and profile survive rejected AP requests");

    assert(call(IDF_START) == ESP_OK && events[WIFI_EVENT_STA_START] == 1);
    assert(!events[WIFI_EVENT_AP_START] && call(IDF_CLIENTS) == ESP_ERR_WIFI_MODE);
    assert(call(IDF_STA_QUALITY) == ESP_ERR_WIFI_NOT_CONNECT);
    assert(call(IDF_AP_QUALITY) == ESP_ERR_WIFI_MODE);
    const idf_op_t omitted[] = {IDF_RAW_TX, IDF_RAW_RATE, IDF_RAW_CALLBACK, IDF_WAKE_INTERVAL,
                                IDF_ROC, IDF_ACTION_TX, IDF_NOW_CHANNEL};
    for (size_t i = 0; i < sizeof(omitted) / sizeof(*omitted); ++i) {
        assert(call(omitted[i]) == ESP_ERR_NOT_SUPPORTED);
    }
    assert(esp_wifi_set_csi(true) == ESP_ERR_NOT_SUPPORTED);
    assert(esp_wifi_set_csi_rx_cb(NULL, NULL) == ESP_ERR_NOT_SUPPORTED);
    assert(esp_wifi_set_promiscuous(true) == ESP_ERR_NOT_SUPPORTED);
    assert(esp_wifi_set_promiscuous_rx_cb(NULL) == ESP_ERR_NOT_SUPPORTED);
    puts("PASS  Station-only APIs reject omitted radio services without linking them");

    assert(call(IDF_SET_PS, .value = WIFI_PS_MAX_MODEM) == ESP_OK && idf.ps == WIFI_PS_MAX_MODEM);
    wifi_scan_config_t scan = {.channel = 6, .scan_time.active = {.min = 10, .max = 60}};
    assert(call(IDF_SCAN, .input = &scan) == ESP_OK);
    clock_us = 1000000;
    idf_scan_tick(1000);
    assert(channel == 6 && probes == 1);
    idf_scan_tick(1060);
    assert(!idf.scanning && channel == idf.home && events[WIFI_EVENT_SCAN_DONE] == 1);
    assert(call(IDF_STOP) == ESP_OK && events[WIFI_EVENT_STA_STOP] == 1);
    assert(call(IDF_START) == ESP_OK && events[WIFI_EVENT_STA_START] == 2);
    assert(call(IDF_STOP) == ESP_OK && !events[WIFI_EVENT_AP_STOP]);
    assert(call(IDF_DEINIT) == ESP_OK && !idf.profiles[0].ssid[0]);
    puts("PASS  Station-only scan, power policy, restart and teardown");
}
