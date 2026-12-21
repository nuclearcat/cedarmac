// SPDX-License-Identifier: MIT
// Stock ESP-IDF only. Use disposable emulator flash and the open "fixture" AP.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <stdio.h>

static EventGroupHandle_t events;

static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    xEventGroupSetBits(events, BIT0);
}

static void sample(esp_err_t expected)
{
    esp_err_t result = esp_wifi_beacon_offset_sample_beacon();
    printf("POWER sample %s\n", esp_err_to_name(result));
    ESP_ERROR_CHECK(result == expected ? ESP_OK : ESP_FAIL);
}

static void toggle_coex(void)
{
    ESP_ERROR_CHECK(esp_wifi_coex_pwr_configure(true));
    ESP_ERROR_CHECK(esp_wifi_coex_pwr_configure(false));
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(events && sta ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL));
    sample(ESP_ERR_WIFI_NOT_INIT);
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = 0;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    sample(ESP_ERR_WIFI_NOT_STARTED);
    toggle_coex();
    wifi_config_t profile = {.sta = {.ssid = "fixture", .channel = 1}};
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &profile));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
    EventBits_t got = xEventGroupWaitBits(events, BIT0, pdTRUE, pdTRUE, pdMS_TO_TICKS(8000));
    ESP_ERROR_CHECK(got & BIT0 ? ESP_OK : ESP_ERR_TIMEOUT);
    sample(ESP_OK);
    toggle_coex();
    ESP_ERROR_CHECK(esp_wifi_disconnect());
    ESP_ERROR_CHECK(esp_wifi_stop());
    sample(ESP_ERR_WIFI_NOT_STARTED);
    ESP_ERROR_CHECK(esp_wifi_deinit());
    ESP_ERROR_CHECK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip));
    esp_netif_destroy_default_wifi(sta);
    vEventGroupDelete(events);
    puts("POWER PASS");
}
