// SPDX-License-Identifier: MIT
// Isolated open IBSS lab. No infrastructure profile or credentials.
#include "cedarmac.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/ip_addr.h"
#include "ping/ping_sock.h"
#include <inttypes.h>
#include <string.h>
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "m5stickc.h"
#endif

static const char tag[] = "ibss-lab";

static void report(esp_ping_handle_t handle, void *arg)
{
    (void)arg;
    uint32_t replies = 0;
    ESP_ERROR_CHECK(esp_ping_get_profile(handle, ESP_PING_PROF_REPLY, &replies, sizeof(replies)));
    ESP_LOGI(tag, "Echo replies %" PRIu32 "/4", replies);
    ESP_ERROR_CHECK(esp_ping_delete_session(handle));
}

static void ping_peer(esp_netif_t *iface)
{
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = 4;
    config.interface = esp_netif_get_netif_impl_index(iface);
    IP_ADDR4(&config.target_addr, 192, 0, 2, 2);
    esp_ping_callbacks_t callbacks = {.on_ping_end = report};
    esp_ping_handle_t handle;
    ESP_ERROR_CHECK(esp_ping_new_session(&config, &callbacks, &handle));
    ESP_ERROR_CHECK(esp_ping_start(handle));
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_t *iface = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(iface ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_dhcpc_stop(iface));
    esp_netif_ip_info_t ip = {0};
    IP4_ADDR(&ip.ip, 192, 0, 2, 1);
    IP4_ADDR(&ip.netmask, 255, 255, 255, 0);
    ESP_ERROR_CHECK(esp_netif_set_ip_info(iface, &ip));

    wifi_init_config_t wifi = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    static const char name[] = "CedarMAC-IBSS";
    cedarmac_ibss_config_t cfg = {.channel = 6, .ssid_len = sizeof(name) - 1};
    memcpy(cfg.ssid, name, cfg.ssid_len);
#ifdef CONFIG_CEDARMAC_IBSS_EXAMPLE_CREATE
    cfg.create = true;
#endif
    ESP_ERROR_CHECK(cedarmac_ibss_start(&cfg));
    bool tested = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5000));
        cedarmac_ibss_status_t s;
        ESP_ERROR_CHECK(cedarmac_ibss_get_status(&s));
        ESP_LOGI(tag, "%s, peers %u, beacons RX/TX %" PRIu32 "/%" PRIu32
                 ", suppressed %" PRIu32 ", clock updates %" PRIu32
                 ", data RX %" PRIu32 ", unicast ACK/fail %" PRIu32 "/%" PRIu32,
                 !s.active ? "Listening" : s.created ? "Created" : "Joined",
                 (unsigned)s.peers, s.beacons_rx, s.beacons_tx, s.suppressed,
                 s.clock_updates, s.data_rx, s.unicast_acked, s.unicast_failed);
        if (s.active && s.peers && !tested) {
            ping_peer(iface);
            tested = true;
        }
        if (!s.peers) {
            tested = false;
        }
    }
}
