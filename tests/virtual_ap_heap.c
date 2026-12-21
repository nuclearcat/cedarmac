// SPDX-License-Identifier: MIT
// Compare the same app with and without sdkconfig.virtual-ap.defaults.
// Use temporary credentials in RAM. No clients or external AP required.
#include "cedarmac.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_rom_sys.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#define CHECK(test) ESP_ERROR_CHECK((test) ? ESP_OK : ESP_FAIL)

static multi_heap_info_t sample(const char *phase)
{
    const unsigned caps = MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL;
    multi_heap_info_t info;
    heap_caps_get_info(&info, caps);
    esp_rom_printf("IDLE %s %u %u %u %u\n", phase, (unsigned)info.total_free_bytes,
                   (unsigned)info.largest_free_block, (unsigned)info.minimum_free_bytes,
                   (unsigned)info.allocated_blocks);
    return info;
}

static void recovered(multi_heap_info_t before, multi_heap_info_t after)
{
    CHECK(after.total_free_bytes >= before.total_free_bytes);
    CHECK(after.allocated_blocks <= before.allocated_blocks);
    CHECK(after.largest_free_block >= before.largest_free_block);
}

static void profile(wifi_config_t *cfg, unsigned number)
{
    *cfg = (wifi_config_t){.ap = {
        .channel = 1, .authmode = WIFI_AUTH_WPA2_PSK, .pairwise_cipher = WIFI_CIPHER_TYPE_CCMP,
        .max_connection = 2, .beacon_interval = 100, .dtim_period = 1, .gtk_rekey_interval = 3600,
    }};
    snprintf((char *)cfg->ap.ssid, sizeof(cfg->ap.ssid), "cedar-idle-%u-%08x", number,
             (unsigned)esp_random());
    for (unsigned i = 0; i < sizeof(cfg->ap.password); i += 8) {
        char hex[9];
        snprintf(hex, sizeof(hex), "%08x", (unsigned)esp_random());
        memcpy(cfg->ap.password + i, hex, 8);
    }
}

static multi_heap_info_t cycle(wifi_mode_t mode, const char *name, bool dual)
{
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));
    ESP_ERROR_CHECK(esp_wifi_start());
    vTaskDelay(pdMS_TO_TICKS(350));
    CHECK((esp_netif_get_handle_from_ifkey("CEDAR_AP_2") != NULL) == dual);
    sample(name);
    ESP_ERROR_CHECK(esp_wifi_stop());
    vTaskDelay(pdMS_TO_TICKS(100));
    CHECK(!esp_netif_get_handle_from_ifkey("CEDAR_AP_2"));
    return sample("stopped");
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static void failed_start(esp_netif_t *ap, multi_heap_info_t configured)
{
    // An overlapping primary subnet fails after the second port is allocated.
    // Preserve the profile and retry without disturbing the application netif.
    esp_netif_ip_info_t saved;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(ap, &saved));
    esp_netif_ip_info_t overlap = saved;
    overlap.ip.addr = overlap.gw.addr = ESP_IP4TOADDR(192, 168, 5, 1);
    esp_err_t err = esp_netif_dhcps_stop(ap);
    CHECK(err == ESP_OK || err == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &overlap));
    for (unsigned i = 0; i < 2; ++i) {
        CHECK(esp_wifi_start() == ESP_ERR_INVALID_ARG);
        vTaskDelay(pdMS_TO_TICKS(100));
        CHECK(!esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY));
        recovered(configured, sample("failed"));
    }
    ESP_ERROR_CHECK(esp_netif_set_ip_info(ap, &saved));
    ESP_ERROR_CHECK(esp_netif_dhcps_start(ap));
}
#endif

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    esp_netif_t *ap = esp_netif_create_default_wifi_ap();
    CHECK(sta && ap);
    vTaskDelay(pdMS_TO_TICKS(100));
    sample("before");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    sample("init");
    cycle(WIFI_MODE_STA, "station", false);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t cfg;
    profile(&cfg, 1);
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
    sample("primary");
    // Warm up the PHY, event loop and DHCP server before checking stops.
    multi_heap_info_t idle = cycle(WIFI_MODE_AP, "ap", false);
    for (unsigned i = 0; i < 2; ++i) {
        recovered(idle, cycle(WIFI_MODE_APSTA, "apsta", false));
        recovered(idle, cycle(WIFI_MODE_STA, "station", false));
        recovered(idle, cycle(WIFI_MODE_AP, "ap", false));
    }
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    profile(&cfg, 2);
    ESP_ERROR_CHECK(cedarmac_ap_set_virtual(&cfg));
    multi_heap_info_t configured = sample("configured");
    CHECK(configured.allocated_blocks == idle.allocated_blocks + 1);
    profile(&cfg, 3);
    ESP_ERROR_CHECK(cedarmac_ap_set_virtual(&cfg));
    recovered(configured, sample("replaced"));
    failed_start(ap, configured);
    for (unsigned i = 0; i < 5; ++i) {
        recovered(configured, cycle(WIFI_MODE_AP, "dual", true));
    }
    ESP_ERROR_CHECK(cedarmac_ap_set_virtual(NULL));
    recovered(idle, sample("cleared"));
#endif
    recovered(idle, cycle(WIFI_MODE_AP, "ap", false));
    ESP_ERROR_CHECK(esp_wifi_deinit());
    vTaskDelay(pdMS_TO_TICKS(100));
    sample("deinit");
    esp_netif_destroy_default_wifi(sta);
    esp_netif_destroy_default_wifi(ap);
    CHECK(heap_caps_check_integrity_all(true));
    esp_rom_printf("IDLE DONE\n");
}
