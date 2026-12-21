// SPDX-License-Identifier: MIT
// One esp_wifi_connect() per fresh ESP Emulator boot. Only the virtual
// AP settings change between failed joins and the two control cases.
#include <assert.h>
#include <stdio.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_rom_serial_output.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef CONFIG_CEDARMAC_IDF_API
void emu_station(bool enable);
#endif

static void observe(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_STA_CONNECTED) {
        puts("RETRY connected");
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
        printf("RETRY disconnected %u\n", ((wifi_event_sta_disconnected_t *)data)->reason);
    } else {
        return;
    }
    puts("RETRY DONE");
}

void app_main(void)
{
    // The runner selects fast (0-2) or all-channel (3-5) over UART0.
    uint8_t choice;
    puts("RETRY READY");
    while (esp_rom_output_rx_one_char(&choice)) {
        vTaskDelay(1);
    }
    assert(choice >= '0' && choice <= '5');
    wifi_config_t profile = {.sta = {
        .ssid = "fixture", .password = "fixture-station", .channel = 1,
        .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        .scan_method = choice < '3' ? WIFI_FAST_SCAN : WIFI_ALL_CHANNEL_SCAN,
        .failure_retry_cnt = (choice - '0') % 3,
    }};
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() ? ESP_OK : ESP_FAIL);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = 0;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, observe, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &profile));
    wifi_config_t read = {0};
    ESP_ERROR_CHECK(esp_wifi_get_config(WIFI_IF_STA, &read));
    printf("RETRY config %d %u\n", read.sta.scan_method, read.sta.failure_retry_cnt);
#ifdef CONFIG_CEDARMAC_IDF_API
    emu_station(true);
#endif
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_connect());
}
