// SPDX-License-Identifier: MIT
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "endpoint.h"
#ifdef CONFIG_CEDARMAC_PEER_STICKC_QUIET
#include "m5stickc.h"
#endif

static esp_err_t tune(uint8_t channel)
{
    return esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_PEER_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(tune(6));
    uint8_t local[6];
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, local));
    now_test_endpoint("idf", local, 6, WIFI_IF_STA, tune);
}
