// SPDX-License-Identifier: MIT
// Use only a fresh disposable NVS partition or QEMU flash image. No radio needed.
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include <stdio.h>
#include <string.h>

#ifndef CONFIG_CEDARMAC_NVS
#error Enable CONFIG_CEDARMAC_NVS for the flash test
#endif

static void check(bool ok)
{
    ESP_ERROR_CHECK(ok ? ESP_OK : ESP_FAIL);
}

static void verify(bool present)
{
    wifi_mode_t mode;
    wifi_country_t country;
    wifi_config_t profile;
    uint8_t protocol;
    ESP_ERROR_CHECK(esp_wifi_get_mode(&mode));
    ESP_ERROR_CHECK(esp_wifi_get_country(&country));
    ESP_ERROR_CHECK(esp_wifi_get_protocol(WIFI_IF_STA, &protocol));
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &profile));
    if (!present) {
        check(mode == WIFI_MODE_STA && !profile.sta.ssid[0] && !profile.sta.password[0]);
        check(!memcmp(country.cc, "01", 2));
        return;
    }
    check(!memcmp(country.cc, "US", 2) && country.policy == WIFI_COUNTRY_POLICY_MANUAL);
    check(protocol == (WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G));
    check(!strcmp((char *)profile.sta.ssid, "fixture-sta"));
    check(!strcmp((char *)profile.sta.password, "example-only"));
    check(profile.sta.scan_method == WIFI_ALL_CHANNEL_SCAN &&
          profile.sta.sort_method == WIFI_CONNECT_AP_BY_SECURITY && profile.sta.failure_retry_cnt == 2);
    check(profile.sta.channel == 6 && profile.sta.listen_interval == 1025);
#ifdef CONFIG_CEDARMAC_STA_ONLY
    check(mode == WIFI_MODE_STA);
#else
    check(mode == WIFI_MODE_APSTA);
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_AP, &profile));
    check(!strcmp((char *)profile.ap.ssid, "fixture-ap") && profile.ap.ssid_hidden);
    check(profile.ap.beacon_interval == 300 && profile.ap.dtim_period == 3 &&
          profile.ap.gtk_rekey_interval == 7200);
    check(profile.ap.authmode == WIFI_AUTH_WPA3_PSK && profile.ap.pmf_cfg.required);
    check(!strcmp((char *)profile.ap.password, "ap-example"));
#endif
}

void app_main(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    check(init.nvs_enable && esp_wifi_start() == ESP_ERR_WIFI_NOT_INIT);
    check(esp_wifi_init(&init) == ESP_ERR_WIFI_NVS);
    ESP_ERROR_CHECK(nvs_flash_init());
    nvs_handle_t test;
    ESP_ERROR_CHECK(nvs_open("test_boot", NVS_READWRITE, &test));
    uint8_t boot = 0;
    esp_err_t err = nvs_get_u8(test, "step", &boot);
    check(err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND);
    if (boot == 0) {
        nvs_handle_t existing;
        check(nvs_open("cedarmac", NVS_READONLY, &existing) == ESP_ERR_NVS_NOT_FOUND);
    }
    if (boot == 2) {
        init.nvs_enable = false;
    }
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    verify(boot == 1 || boot == 3);
    if (boot == 0) {
        wifi_config_t sta = {.sta = {
            .ssid = "fixture-sta", .password = "example-only", .channel = 6,
            .threshold.authmode = WIFI_AUTH_WPA2_PSK, .listen_interval = 1025,
            .scan_method = WIFI_ALL_CHANNEL_SCAN, .sort_method = WIFI_CONNECT_AP_BY_SECURITY,
            .failure_retry_cnt = 2,
        }};
#ifndef CONFIG_CEDARMAC_STA_ONLY
        wifi_config_t ap = {.ap = {
            .ssid = "fixture-ap", .password = "ap-example", .ssid_hidden = 1,
            .authmode = WIFI_AUTH_WPA3_PSK, .channel = 6,
            .beacon_interval = 300, .dtim_period = 3, .gtk_rekey_interval = 7200,
        }};
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
#endif
        ESP_ERROR_CHECK(esp_wifi_set_country_code("US", false));
        ESP_ERROR_CHECK(esp_wifi_set_protocol(WIFI_IF_STA, WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta));
        verify(true);
    } else if (boot == 1 || boot == 2) {
        wifi_config_t temp = {.sta.ssid = "volatile"};
        ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &temp));
        ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));
        ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &temp));
        check(!strcmp((char *)temp.sta.ssid, "volatile"));
        ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_STA, WIFI_BW20));
        if (boot == 2) {
            ESP_ERROR_CHECK(esp_wifi_restore());
        }
    } else if (boot == 3) {
        ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
        ESP_ERROR_CHECK(esp_wifi_restore());
        verify(false);
        uint8_t step;
        ESP_ERROR_CHECK(nvs_get_u8(test, "step", &step));
        check(step == boot);
    }
    ESP_ERROR_CHECK(esp_wifi_deinit());
    if (boot < 4) {
        ESP_ERROR_CHECK(nvs_set_u8(test, "step", boot + 1));
        ESP_ERROR_CHECK(nvs_commit(test));
        nvs_close(test);
        printf("NVS boot %u complete\n", boot + 1);
        esp_restart();
    }
    nvs_close(test);
    puts("NVS PASS on boot 5");
}
