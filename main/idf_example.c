// SPDX-License-Identifier: MIT
// Small ESP-IDF application. It uses only public interfaces and never
// prints, stores or connects to any of the networks seen by the scan.
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "m5stickc.h"
#endif

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *station = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(station ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    config.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&config));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_PASSIVE};
    ESP_ERROR_CHECK(esp_wifi_scan_start(&scan, true));
    uint16_t count;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&count));
    ESP_ERROR_CHECK(esp_wifi_clear_ap_list());
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    esp_netif_destroy_default_wifi(station);
    ESP_LOGI("example", "Scan complete, %u networks. Wi-Fi stopped.", count);
}
