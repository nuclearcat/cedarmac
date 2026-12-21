// SPDX-License-Identifier: MIT
// Run in ESP Emulator with the open virtual AP "fixture" on channel 1.
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_ap_get_sta_list.h"
#include "esp_wifi_default.h"
#include "esp_wifi_netif.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
#include "ap_client_fixture.h"
#include "cedarmac.h"
#endif

#define CHECK(condition) ESP_ERROR_CHECK((condition) ? ESP_OK : ESP_FAIL)
static EventGroupHandle_t events;
static atomic_uint received;
void emu_station(bool enable);

static void lease(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ip_event_got_ip_t *event = data;
    CHECK(event->esp_netif == arg && event->ip_info.ip.addr);
    xEventGroupSetBits(events, 1);
}

static void check_station_lease(esp_netif_t *sta)
{
    CHECK(xEventGroupWaitBits(events, 1, pdTRUE, pdTRUE, pdMS_TO_TICKS(8000)) & 1);
    CHECK(esp_netif_is_netif_up(sta));
#if CONFIG_LWIP_ND6_SUPPORT_STATIC_ENTRIES
    const uint8_t peer[6] = {2, 1, 2, 3, 4, 5};
    ESP_ERROR_CHECK(esp_wifi_netif_set_static_neighbor(WIFI_IF_STA, peer, true));
    ESP_ERROR_CHECK(esp_wifi_netif_set_static_neighbor(WIFI_IF_STA, peer, false));
    puts("NETIF station neighbor");
#endif
}

static esp_err_t count_input(esp_netif_t *iface, void *buffer, size_t length, void *eb)
{
    CHECK(iface && !strcmp(esp_netif_get_ifkey(iface), "TEST_STA") && buffer && eb && length >= 14);
    atomic_fetch_add(&received, 1);
    return esp_netif_receive(iface, buffer, length, eb);
}

static void reject_duplicate(esp_netif_t *iface)
{
    wifi_netif_driver_t original = esp_netif_get_io_driver(iface);
    wifi_netif_driver_t extra = esp_wifi_create_if_driver(WIFI_IF_STA);
    CHECK(original && extra && original != extra);
    CHECK(esp_netif_attach(iface, extra) == ESP_ERR_ESP_NETIF_DRIVER_ATTACH_FAILED);
    esp_wifi_destroy_if_driver(extra);
    CHECK(esp_netif_get_io_driver(iface) == original);
    uint8_t mac[6], expected[6];
    if (esp_wifi_is_if_ready_when_started(original)) {
        ESP_ERROR_CHECK(esp_netif_get_mac(iface, expected));
    } else {
        ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, expected));
    }
    ESP_ERROR_CHECK(esp_wifi_get_if_mac(original, mac));
    CHECK(!memcmp(mac, expected, sizeof(mac)));
}

static void custom_driver(esp_netif_t *sta)
{
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
    CHECK(!esp_wifi_create_if_driver(WIFI_IF_MAX));
    wifi_netif_driver_t driver = esp_wifi_create_if_driver(WIFI_IF_STA);
    CHECK(driver);
    ESP_ERROR_CHECK(esp_netif_attach(sta, driver));
    CHECK(esp_netif_get_io_driver(sta) == driver);
    reject_duplicate(sta);
    ESP_ERROR_CHECK(esp_wifi_set_default_wifi_sta_handlers());
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    esp_wifi_destroy_if_driver(driver);  // A live port must retain its binding.
    CHECK(esp_netif_get_io_driver(sta) == driver);
    ESP_ERROR_CHECK(esp_wifi_register_if_rxcb(driver, esp_netif_receive, sta));
    ESP_ERROR_CHECK(esp_wifi_register_if_rxcb(driver, count_input, sta));
    ESP_ERROR_CHECK(esp_wifi_connect());
    check_station_lease(sta);
    CHECK(atomic_load(&received));
    ESP_ERROR_CHECK(esp_wifi_disconnect());
    ESP_ERROR_CHECK(esp_wifi_stop());
    esp_wifi_destroy_if_driver(driver);
    CHECK(!esp_netif_get_io_driver(sta));
    // The high-level cleanup also owns and releases an explicit handle.
    driver = esp_wifi_create_if_driver(WIFI_IF_STA);
    CHECK(driver);
    ESP_ERROR_CHECK(esp_netif_attach(sta, driver));
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
    CHECK(!esp_netif_get_io_driver(sta));
    ESP_ERROR_CHECK(esp_netif_attach_wifi_station(sta));
    puts("NETIF custom driver lease");
}

static void station(void)
{
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    base.if_key = "TEST_STA";
    base.if_desc = "example_netif_sta";
    base.route_prio = 128;
    base.mac[0] = 2;
    base.mac[5] = 9;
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
    reject_duplicate(sta);
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_netif_get_mac(sta, mac));
    CHECK(!memcmp(mac, base.mac, sizeof(mac)));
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
        check_station_lease(sta);
        ESP_ERROR_CHECK(esp_wifi_disconnect());
        ESP_ERROR_CHECK(esp_wifi_stop());
        CHECK(esp_netif_get_io_driver(sta) && !esp_netif_is_netif_up(sta));
        puts("NETIF station lease");
    }
    custom_driver(sta);
    emu_station(false);
    ESP_ERROR_CHECK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, lease));
    ESP_ERROR_CHECK(esp_wifi_deinit());
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta));
    CHECK(!esp_netif_get_io_driver(sta) && esp_netif_get_route_prio(sta) == 128);
    CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(sta) == ESP_ERR_INVALID_ARG);
    ESP_ERROR_CHECK(esp_netif_attach_wifi_station(sta));
    esp_wifi_destroy_if_driver(esp_netif_get_io_driver(sta));
    CHECK(!esp_netif_get_io_driver(sta));
    esp_netif_destroy(sta);
    CHECK(!esp_netif_get_handle_from_ifkey("TEST_STA"));
}

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
static void guest_lease(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    ip_event_assigned_ip_to_client_t *event = data;
    CHECK(event->esp_netif == arg && event->ip.addr == ESP_IP4TOADDR(192, 168, 5, 2));
    xEventGroupSetBits(events, BIT1);
}

static void guest_addresses(void)
{
    esp_netif_t *guest = esp_netif_get_handle_from_ifkey(CEDARMAC_VIRTUAL_AP_IFKEY);
    CHECK(guest);
    reject_duplicate(guest);
    wifi_sta_list_t clients = {.num = 2};
    uint8_t mac[] = {2, 0, 0, 0, 0, 1};
    memcpy(clients.sta[0].mac, mac, sizeof(mac));
    mac[5] = 2;
    memcpy(clients.sta[1].mac, mac, sizeof(mac));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, guest_lease, guest));
    request_test_lease(guest, 5, clients.sta[0].mac);
    CHECK(xEventGroupWaitBits(events, BIT1, pdTRUE, pdTRUE, pdMS_TO_TICKS(3000)) & BIT1);
    ESP_ERROR_CHECK(esp_event_handler_unregister(IP_EVENT, IP_EVENT_ASSIGNED_IP_TO_CLIENT, guest_lease));
    cache_test_address(guest, clients.sta[1].mac, ESP_IP4TOADDR(192, 168, 5, 223));
    wifi_sta_mac_ip_list_t ips;
    ESP_ERROR_CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips));
    CHECK(ips.num == 2 && !ips.sta[0].ip.addr && !ips.sta[1].ip.addr);
    puts("NETIF second AP lease and ARP isolated");
}
#endif

static void access_point(void)
{
    wifi_sta_list_t clients = {0};
    wifi_sta_mac_ip_list_t ips = {.num = -1};
    CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips) == ESP_ERR_ESP_NETIF_IF_NOT_READY);
    CHECK(ips.num == -1);
#ifdef CONFIG_CEDARMAC_STA_ONLY
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    CHECK(!esp_wifi_create_if_driver(WIFI_IF_AP));
    CHECK(!esp_netif_create_wifi(WIFI_IF_AP, &base));
    CHECK(esp_wifi_set_default_wifi_ap_handlers() == ESP_ERR_NOT_SUPPORTED);
#else
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_AP();
    base.if_key = "TEST_AP";
    esp_netif_config_t config = {.base = &base, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_AP};
    esp_netif_t *ap = esp_netif_new(&config);
    CHECK(ap && !esp_netif_get_io_driver(ap));
    wifi_netif_driver_t wrong = esp_wifi_create_if_driver(WIFI_IF_STA);
    CHECK(wrong && esp_netif_attach(ap, wrong) == ESP_ERR_ESP_NETIF_DRIVER_ATTACH_FAILED);
    esp_wifi_destroy_if_driver(wrong);
    CHECK(!esp_netif_get_io_driver(ap));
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
    // A custom AP key must never be used in place of WIFI_AP_DEF.
    CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips) == ESP_ERR_ESP_NETIF_IF_NOT_READY);
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    ESP_ERROR_CHECK(esp_wifi_clear_default_wifi_driver_and_handlers(ap));
    CHECK(!esp_netif_get_io_driver(ap));
    esp_netif_destroy(ap);
    ap = esp_netif_create_wifi(WIFI_IF_AP, &base);
    CHECK(ap && esp_netif_get_io_driver(ap));
    esp_netif_destroy_default_wifi(ap);
    CHECK(!esp_netif_get_handle_from_ifkey(base.if_key));
    ap = esp_netif_create_default_wifi_ap();
    CHECK(ap);
    clients.num = -1;
    CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips) == ESP_ERR_ESP_NETIF_INVALID_PARAMS);
    clients.num = ESP_WIFI_MAX_CONN_NUM + 1;
    CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips) == ESP_ERR_ESP_NETIF_INVALID_PARAMS);
    CHECK(ips.num == -1);
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &profile));
    wifi_config_t guest = {.ap = {.ssid = "second", .max_connection = 1}};
    ESP_ERROR_CHECK(cedarmac_ap_set_virtual(&guest));
    ESP_ERROR_CHECK(esp_wifi_start());
    guest_addresses();
    ESP_ERROR_CHECK(esp_wifi_stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
#endif
    esp_netif_destroy_default_wifi(ap);
    clients.num = 0;
    CHECK(esp_wifi_ap_get_sta_list_with_ip(&clients, &ips) == ESP_ERR_ESP_NETIF_IF_NOT_READY);
    puts("NETIF manual and default AP actions");
#endif
}

void app_main(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    CHECK(events);
    esp_wifi_destroy_if_driver(NULL);
    CHECK(!esp_wifi_is_if_ready_when_started(NULL));
    CHECK(esp_wifi_register_if_rxcb(NULL, NULL, NULL) == ESP_ERR_INVALID_ARG);
    station();
    access_point();
    esp_netif_t *sta = esp_netif_create_default_wifi_sta();
    CHECK(sta && esp_netif_create_default_wifi_sta() == sta);
    esp_netif_destroy_default_wifi(sta);
    vEventGroupDelete(events);
    puts("NETIF PASS");
}
