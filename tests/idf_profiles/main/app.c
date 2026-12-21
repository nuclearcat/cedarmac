// SPDX-License-Identifier: MIT
// Emulator only. All profiles are synthetic. Wi-Fi never starts.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const struct {
    uint32_t length;
    uint8_t bytes[32];
} fixture = {sizeof("FixtureLab") - 1, "FixtureLab"};
static const uint8_t fixture_password[64] = "Fixture42";

static void check_record(void)
{
    nvs_handle_t handle;
    ESP_ERROR_CHECK(nvs_open("nvs.net80211", NVS_READONLY, &handle));
    uint8_t ssid[sizeof(fixture)], password[sizeof(fixture_password)];
    size_t n = sizeof(ssid);
    ESP_ERROR_CHECK(nvs_get_blob(handle, "sta.ssid", ssid, &n));
    assert(n == sizeof(ssid) && !memcmp(ssid, &fixture, n));
    n = sizeof(password);
    ESP_ERROR_CHECK(nvs_get_blob(handle, "sta.pswd", password, &n));
    assert(n == sizeof(password) && !memcmp(password, fixture_password, n));
    nvs_close(handle);
}

static void test(const char *label, wifi_interface_t role, wifi_config_t in)
{
    wifi_config_t out = {0};
    esp_err_t e = esp_wifi_set_config(role, &in);
    if (e == ESP_OK) {
        ESP_ERROR_CHECK(esp_wifi_get_config(role, &out));
    }
    printf("PROBE %s %s", label, esp_err_to_name(e));
    if (e == ESP_OK && role == WIFI_IF_STA) {
        printf(" auth=%d mbo=%u ft=%u td=%u sae_id=%d pk=%d retry=%u owe=%d rm=%u btm=%u scan=%d",
               out.sta.threshold.authmode, out.sta.mbo_enabled, out.sta.ft_enabled,
               out.sta.transition_disable, !!out.sta.sae_h2e_identifier[0], out.sta.sae_pk_mode,
               out.sta.failure_retry_cnt, out.sta.owe_enabled, out.sta.rm_enabled,
               out.sta.btm_enabled, out.sta.scan_method);
    } else if (e == ESP_OK) {
        printf(" auth=%d cipher=%d max=%u idle=%u compat=%u td=%u", out.ap.authmode,
               out.ap.pairwise_cipher, out.ap.max_connection, out.ap.bss_max_idle_cfg.period,
               out.ap.wpa3_compatible_mode, out.ap.transition_disable);
    }
    puts("");
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    check_record();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    cfg.espnow_max_encrypt_num = 2;
#endif
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    wifi_config_t saved = {0};
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &saved));
    bool loaded = !memcmp(saved.sta.ssid, fixture.bytes, sizeof(fixture.bytes));
    assert(loaded == !memcmp(saved.sta.password, fixture_password, sizeof(fixture_password)));
    printf("PROBE stored nvs=%d loaded=%d\n", cfg.nvs_enable, loaded);
    printf("PROBE flash %s\n", esp_err_to_name(esp_wifi_set_storage(WIFI_STORAGE_FLASH)));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    const wifi_config_t s = {.sta = {
        .ssid = "LabStation", .password = "fixture42", .threshold.authmode = WIFI_AUTH_WPA2_PSK,
    }};
    wifi_config_t c = s;
    test("sta.wpa2", WIFI_IF_STA, c);
    c.sta.ft_enabled = c.sta.rm_enabled = c.sta.btm_enabled = true;
    test("sta.11kvr", WIFI_IF_STA, c);
    c.sta.mbo_enabled = true;
    test("sta.11kvr_mbo", WIFI_IF_STA, c);
    c = s;
    c.sta.failure_retry_cnt = 2;
    test("sta.fast_scan_retry", WIFI_IF_STA, c);
    c.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    test("sta.all_scan_retry", WIFI_IF_STA, c);
    c = s;
    c.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    c.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    test("sta.wpa3", WIFI_IF_STA, c);
    c.sta.transition_disable = 1;
    test("sta.transition_disable", WIFI_IF_STA, c);
    c.sta.transition_disable = 0;
    c.sta.sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT;
    memcpy(c.sta.sae_h2e_identifier, "lab", 3);
    test("sta.h2e_identifier", WIFI_IF_STA, c);
    memset(c.sta.sae_h2e_identifier, 0, sizeof(c.sta.sae_h2e_identifier));
    c.sta.sae_pk_mode = WPA3_SAE_PK_MODE_ONLY;
    test("sta.sae_pk_only", WIFI_IF_STA, c);
    c = s;
    c.sta.threshold.authmode = WIFI_AUTH_WAPI_PSK;
    test("sta.wapi", WIFI_IF_STA, c);
    c = (wifi_config_t){
        .sta = {.ssid = "LabStation", .threshold.authmode = WIFI_AUTH_WPA2_ENTERPRISE}};
    test("sta.enterprise", WIFI_IF_STA, c);
    c.sta.threshold.authmode = WIFI_AUTH_DPP;
    test("sta.dpp", WIFI_IF_STA, c);
    c.sta.threshold.authmode = WIFI_AUTH_OWE;
    c.sta.owe_enabled = 1;
    test("sta.owe", WIFI_IF_STA, c);
    const wifi_config_t a = {.ap = {
        .ssid = "LabSoftAP", .password = "fixture42", .authmode = WIFI_AUTH_WPA2_PSK,
        .channel = 6, .max_connection = 4,
    }};
    c = a;
    test("ap.wpa2", WIFI_IF_AP, c);
    c.ap.max_connection = 8;
    test("ap.eight_clients", WIFI_IF_AP, c);
    c = a;
    c.ap.bss_max_idle_cfg.period = 60;
    test("ap.bss_idle", WIFI_IF_AP, c);
    c = a;
    c.ap.wpa3_compatible_mode = 1;
    test("ap.wpa3_compatible", WIFI_IF_AP, c);
    c = a;
    c.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    test("ap.transition", WIFI_IF_AP, c);
    c.ap.transition_disable = 1;
    test("ap.transition_disable", WIFI_IF_AP, c);
    c = a;
    c.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    c.ap.pairwise_cipher = WIFI_CIPHER_TYPE_TKIP_CCMP;
    test("ap.wpa_wpa2", WIFI_IF_AP, c);
    c = a;
    c.ap.authmode = WIFI_AUTH_WPA3_PSK;
    test("ap.wpa3", WIFI_IF_AP, c);
    c = (wifi_config_t){
        .ap = {.ssid = "LabSoftAP", .authmode = WIFI_AUTH_OWE, .channel = 6, .max_connection = 4}};
    test("ap.owe", WIFI_IF_AP, c);
    ESP_ERROR_CHECK(esp_wifi_deinit());
    check_record();
    puts("PROBE DONE");
}
