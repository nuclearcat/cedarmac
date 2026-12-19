// SPDX-License-Identifier: MIT
#include <inttypes.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "ping/ping_sock.h"

#include "cedarmac.h"
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "m5stickc.h"
#endif

#ifdef CONFIG_CEDARMAC_BENCHMARK
#include "benchmark.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#endif

static const char *TAG = "wifi-test";

#ifndef CONFIG_CEDARMAC_SOFTAP
#ifdef CONFIG_CEDARMAC_PING_GATEWAY
static void ping_finished(esp_ping_handle_t session, void *ctx)
{
    uint32_t sent = 0, replies = 0;
    esp_ping_get_profile(session, ESP_PING_PROF_REQUEST, &sent, sizeof(sent));
    esp_ping_get_profile(session, ESP_PING_PROF_REPLY, &replies, sizeof(replies));
    ESP_LOGI(TAG, "Gateway ping received %" PRIu32 " of %" PRIu32 " replies", replies, sent);
    esp_ping_delete_session(session);
}

static void ping_gateway(const esp_ip4_addr_t *gateway)
{
    if (gateway->addr == 0) {
        ESP_LOGW(TAG, "DHCP supplied no gateway, skipping ping");
        return;
    }
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = 3;
    ip_addr_set_ip4_u32(&config.target_addr, gateway->addr);
    const esp_ping_callbacks_t callbacks = {.on_ping_end = ping_finished};
    esp_ping_handle_t session = NULL;
    esp_err_t err = esp_ping_new_session(&config, &callbacks, &session);
    if (err == ESP_OK) {
        err = esp_ping_start(session);
        if (err != ESP_OK) {
            esp_ping_delete_session(session);
        }
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Gateway ping failed to start (%s)", esp_err_to_name(err));
    }
}
#endif

#ifdef CONFIG_CEDARMAC_BENCHMARK
static void benchmark_task(void *arg)
{
    const esp_netif_ip_info_t *info = arg;
    benchmark_run(info->ip.addr, info->netmask.addr, 5001, 180);
    vTaskDelete(NULL);
}

static void start_benchmark(const esp_netif_ip_info_t *info)
{
    // Only arm once per boot. A DHCP renewal must not reopen the listeners.
    static bool started;
    static esp_netif_ip_info_t address;
    if (!started) {
        address = *info;
        started = xTaskCreate(benchmark_task, "iperf-rx", 4096, &address, 5, NULL) == pdPASS;
        if (!started) {
            ESP_LOGE(TAG, "Unable to start benchmark task");
        }
    }
}
#endif

static void got_ip(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *event = data;
    const esp_netif_ip_info_t *info = &event->ip_info;
    ESP_LOGI(TAG, "DHCP address " IPSTR ", mask " IPSTR ", gateway " IPSTR,
             IP2STR(&info->ip), IP2STR(&info->netmask), IP2STR(&info->gw));
#ifdef CONFIG_CEDARMAC_PING_GATEWAY
    ping_gateway(&info->gw);
#endif
#ifdef CONFIG_CEDARMAC_BENCHMARK
    start_benchmark(info);
#endif
}

#endif // !CONFIG_CEDARMAC_SOFTAP

void app_main(void)
{
    ESP_LOGI(TAG, "CedarMAC for ESP32");
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
#ifdef CONFIG_ESP_PHY_CALIBRATION_AND_DATA_STORAGE
    ESP_ERROR_CHECK(nvs_flash_init());
#endif
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
#ifdef CONFIG_CEDARMAC_SOFTAP
    ESP_ERROR_CHECK(cedarmac_softap_start());
#else
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, got_ip, NULL));
    ESP_ERROR_CHECK(cedarmac_start());
#endif
}
