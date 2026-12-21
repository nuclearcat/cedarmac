// SPDX-License-Identifier: MIT
// Run tools/configure.py --dual-softap before building this example.
#include "cedarmac.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include <string.h>
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "m5stickc.h"
#endif

#ifndef CONFIG_CEDARMAC_VIRTUAL_AP
#error "Add sdkconfig.virtual-ap.defaults after sdkconfig.api.defaults"
#endif
#if !__has_include("../dual-softap.local.h")
#error "Run python3 tools/configure.py --dual-softap to create the two private AP profiles"
#endif
#include "../dual-softap.local.h"

static const char tag[] = "dual-ap";

static void lease(void *primary, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_assigned_ip_to_client_t *event = data;
    if (event->esp_netif == primary) {
        ESP_LOGI(tag, "Primary DHCP lease");
    } else if (event->esp_netif == esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY)) {
        ESP_LOGI(tag, "Second DHCP lease");
    }
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *primary = esp_netif_create_default_wifi_ap();
    ESP_ERROR_CHECK(primary ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, lease, primary));

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t first = {.ap = {
        .ssid_len = sizeof(PRIMARY_SSID) - 1,
        .authmode = WIFI_AUTH_WPA2_PSK, .pairwise_cipher = WIFI_CIPHER_TYPE_CCMP,
        .channel = SOFTAP_CHANNEL, .max_connection = 2, .beacon_interval = 100,
        .dtim_period = 1, .gtk_rekey_interval = 3600,
    }};
    wifi_config_t second = {.ap = {
        .ssid_len = sizeof(SECOND_SSID) - 1,
        .authmode = WIFI_AUTH_WPA2_PSK, .pairwise_cipher = WIFI_CIPHER_TYPE_CCMP,
        .max_connection = 2, .dtim_period = 3, .gtk_rekey_interval = 3600,
    }};
    // Full-length SSIDs and 64-digit PSKs fill the fields without a trailing NUL.
    memcpy(first.ap.ssid, PRIMARY_SSID, first.ap.ssid_len);
    memcpy(first.ap.password, PRIMARY_PSK, sizeof(first.ap.password));
    memcpy(second.ap.ssid, SECOND_SSID, second.ap.ssid_len);
    memcpy(second.ap.password, SECOND_PSK, sizeof(second.ap.password));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &first));
    // The second AP inherits the channel and beacon interval.
    ESP_ERROR_CHECK(cedarmac_ap_set_virtual(&second));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(tag, "Two WPA2 networks on channel %u, gateways 192.168.4.1 and 192.168.5.1", SOFTAP_CHANNEL);
}
