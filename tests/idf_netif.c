// SPDX-License-Identifier: MIT
// Run in ESP Emulator with the open virtual AP "fixture" on channel 1.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <stdio.h>
#include <string.h>

#define CHECK(condition) ESP_ERROR_CHECK((condition) ? ESP_OK : ESP_FAIL)
static EventGroupHandle_t events;
void emu_station(bool enable);

static void lease(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ip_event_got_ip_t *event = data;
    CHECK(event->esp_netif == arg && event->ip_info.ip.addr);
    xEventGroupSetBits(events, 1);
}

static void station(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    base.if_key = "TEST_STA";
    base.if_desc = "example_netif_sta";
    base.route_prio = 128;
    CHECK(!esp_netif_create_wifi(WIFI_IF_STA, NULL));
    CHECK(!esp_netif_create_wifi(WIFI_IF_MAX, &base));
    esp_netif_t *sta = esp_netif_create_wifi(WIFI_IF_STA, &base);
    CHECK(sta && esp_netif_get_handle_from_ifkey(base.if_key) == sta);
    CHECK(esp_netif_get_route_prio(sta) == 128 && !strcmp(esp_netif_get_desc(sta), base.if_desc));
    CHECK(!esp_netif_create_default_wifi_sta());
    base.if_key = "TEST_DUP";
    CHECK(!esp_netif_create_wifi(WIFI_IF_STA, &base));
    CHECK(!esp_netif_get_handle_from_ifkey(base.if_key));
    CHECK(esp_netif_attach_wifi_station(sta) == ESP_ERR_INVALID_STATE);
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_sta_handlers());
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_sta_handlers());
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, lease, sta));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    wifi_config_t profile = {.sta = {.ssid = "fixture", .channel = 1}};
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &profile));
    emu_station(true);
    for (unsigned i = 0; i < 2; ++i) {
        ESP_ERROR_CHECK(esp_wifi_start());
        ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
        CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta) == ESP_ERR_INVALID_STATE);
        ESP_ERROR_CHECK(esp_wifi_connect());
        CHECK(xEventGroupWaitBits(events, 1, pdTRUE, pdTRUE, pdMS_TO_TICKS(8000)) & 1);
        CHECK(esp_netif_is_netif_up(sta));
        ESP_ERROR_CHECK(esp_wifi_disconnect());
        ESP_ERROR_CHECK(esp_wifi_stop());
        CHECK(esp_netif_get_io_driver(sta) && !esp_netif_is_netif_up(sta));
        puts("NETIF station lease");
    }
    emu_station(false);
    ESP_ERROR_CHECK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, lease));
    ESP_ERROR_CHECK(esp_wifi_deinit());
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
    CHECK(!esp_netif_get_io_driver(sta) && esp_netif_get_route_prio(sta) == 128);
    CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_netif_attach_wifi_station(sta));
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
    esp_netif_destroy(sta);
    CHECK(!esp_netif_get_handle_from_ifkey("TEST_STA"));
}

static void access_point(void)
{
#ifdef CONFIG_CEDARMAC_STA_ONLY
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    CHECK(!esp_netif_create_wifi(WIFI_IF_AP, &base));
    CHECK(esp_wifi_set_default_wifi_ap_handlers() == ESP_ERR_NOT_SUPPORTED);
#else
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    base.if_key = "TEST_AP";
    esp_netif_config_t config = {.base = &base, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP};
    esp_netif_t *ap = esp_netif_new(&config);
    CHECK(ap && !esp_netif_get_io_driver(ap));
    CHECK(esp_netif_attach_wifi_station(ap) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_netif_attach_wifi_ap(ap));
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t profile = {.ap = {.ssid = "virtual-ap", .channel = 1, .max_connection = 1}};
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &profile));
    ESP_ERROR_CHECK(esp_wifi_start());
    CHECK(!esp_netif_is_netif_up(ap));
    CHECK(esp_wifi_set_default_wifi_ap_handlers() == ESP_ERR_INVALID_STATE);
    CHECK(esp_wifi_set_default_wifi_sta_handlers() == ESP_ERR_INVALID_STATE);
    // Both constructors enable the shared handlers too. A failed attempt
    // must leave the other role manual across the next restart.
    CHECK(!esp_netif_create_default_wifi_sta());
    esp_netif_inherent_config_t sta = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    CHECK(!esp_netif_get_handle_from_ifkey(sta.if_key));
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_start());
    CHECK(!esp_netif_is_netif_up(ap));
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_ap_handlers());
    ESP_ERROR_CHECK(esp_wifi_start());
    CHECK(esp_netif_is_netif_up(ap));
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(ap));
    CHECK(!esp_netif_get_io_driver(ap));
    esp_netif_destroy(ap);
    ap = esp_netif_create_wifi(WIFI_IF_AP, &base);
    CHECK(ap && esp_netif_get_io_driver(ap));
    esp_netif_destroy_default_wifi(ap);
    CHECK(!esp_netif_get_handle_from_ifkey(base.if_key));
    puts("NETIF manual and default AP actions");
#endif
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    CHECK(events);
    station();
    access_point();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    CHECK(sta && esp_netif_create_default_wifi_sta() == sta);
    esp_netif_destroy_default_wifi(sta);
    vEventGroupDelete(events);
    puts("NETIF PASS");
}
