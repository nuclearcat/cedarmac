// SPDX-License-Identifier: MIT
// SmartConfig lab example. Run on a disposable test network. The application
// owns the decision to join and keeps the resulting Wi-Fi profile in RAM.
#include "sdkconfig.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_smartconfig.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <string.h>

enum { ACKED = 1, FAILED = 2 };
static const char *tag = "setup";

#if defined(CONFIG_CEDARMAC_SC_EXAMPLE_AIRKISS)
static const smartconfig_type_t protocol = SC_TYPE_AIRKISS;
static const char *phone_mode = "AirKiss";
#elif defined(CONFIG_CEDARMAC_SC_EXAMPLE_COMBINED)
static const smartconfig_type_t protocol = SC_TYPE_ESPTOUCH_AIRKISS;
static const char *phone_mode = "ESPTouch v1 or AirKiss";
#else
static const smartconfig_type_t protocol = SC_TYPE_ESPTOUCH;
static const char *phone_mode = "ESPTouch v1";
#endif

static esp_err_t join(const smartconfig_event_got_ssid_pswd_t *e)
{
    wifi_config_t profile = {0};
    memcpy(profile.sta.ssid, e->ssid, sizeof(e->ssid));
    memcpy(profile.sta.password, e->password, sizeof(e->password));
    profile.sta.bssid_set = e->bssid_set;
    memcpy(profile.sta.bssid, e->bssid, sizeof(e->bssid));
    if (e->password[0]) {
        profile.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &profile);
    volatile uint8_t *p = (volatile uint8_t *)&profile;
    for (size_t i = 0; i < sizeof(profile); ++i) {
        p[i] = 0;
    }
    return err == ESP_OK ? esp_wifi_connect() : err;
}

static void setup(void *arg, esp_event_base_t base, int32_t event, void *data)
{
    EventGroupHandle_t result = arg;
    if (event == SC_EVENT_FOUND_CHANNEL) {
        ESP_LOGI(tag, "Found setup channel");
    } else if (event == SC_EVENT_GOT_SSID_PSWD) {
        ESP_LOGI(tag, "Received settings, joining network");
        if (join(data) != ESP_OK) {
            xEventGroupSetBits(result, FAILED);
        }
    } else if (event == SC_EVENT_SEND_ACK_DONE) {
        xEventGroupSetBits(result, ACKED);
    }
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    EventGroupHandle_t result = xEventGroupCreate();
    ESP_ERROR_CHECK(sta && result ? ESP_OK : ESP_ERR_NO_MEM);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_event_handler_register(SC_EVENT, ESP_EVENT_ANY_ID, setup, result));
    ESP_ERROR_CHECK(esp_wifi_start());

    smartconfig_start_config_t cfg = SMARTCONFIG_START_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_smartconfig_set_type(protocol));
    ESP_ERROR_CHECK(esp_smartconfig_start(&cfg));
    ESP_LOGI(tag, "Start %s on the phone within 90 seconds", phone_mode);
    EventBits_t bits = xEventGroupWaitBits(result, ACKED | FAILED, pdTRUE, pdFALSE, pdMS_TO_TICKS(90000));
    ESP_ERROR_CHECK(esp_event_handler_unregister(SC_EVENT, ESP_EVENT_ANY_ID, setup));
    ESP_ERROR_CHECK(esp_smartconfig_stop());
    vEventGroupDelete(result);
    if (bits & ACKED) {
        ESP_LOGI(tag, "Connected, IPv4 ready, replies sent");
    } else {
        ESP_LOGW(tag, "Setup failed or timed out, stopping Wi-Fi");
        ESP_ERROR_CHECK(esp_wifi_stop());
        ESP_ERROR_CHECK(esp_wifi_deinit());
        esp_netif_destroy_default_wifi(sta);
    }
}
