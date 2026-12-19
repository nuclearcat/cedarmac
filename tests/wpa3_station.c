// SPDX-License-Identifier: MIT
// Temporary USB test application. The SSID and SAE password arrive
// after boot. Never echo the input or include it in a log or a build.
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "ping/ping_sock.h"
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "../main/m5stickc.h"
#endif
#include <stdatomic.h>
#include <stdio.h>
#include <unistd.h>

enum { LEASE = 1, LOST = 2, DONE = 4, PINGS = 10 };
static EventGroupHandle_t events;
static esp_netif_t *iface;
static atomic_uint authmode, replies, reason;

static void event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        authmode = ((const wifi_event_sta_connected_t *)data)->authmode;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        reason = ((const wifi_event_sta_disconnected_t *)data)->reason;
        xEventGroupSetBits(events, LOST);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP &&
               ((const ip_event_got_ip_t *)data)->esp_netif == iface) {
        xEventGroupSetBits(events, LEASE);
    }
}

static bool wait_for(unsigned mask, unsigned expected, unsigned ms)
{
    EventBits_t bits = xEventGroupWaitBits(events, mask, pdTRUE, pdFALSE, pdMS_TO_TICKS(ms));
    return (bits & mask) == expected;
}

static void ping_done(esp_ping_handle_t handle, void *arg)
{
    uint32_t count = 0;
    esp_ping_get_profile(handle, ESP_PING_PROF_REPLY, &count, sizeof(count));
    replies = count;
    esp_ping_delete_session(handle);
    xEventGroupSetBits(events, DONE);
}

static bool check_link(unsigned attempt)
{
    xEventGroupClearBits(events, LEASE | LOST | DONE);
    authmode = WIFI_AUTH_UNKNOWN;
    reason = replies = 0;
    wifi_ap_record_t record = {0};
    esp_netif_ip_info_t info;
    if (esp_wifi_connect() != ESP_OK || !wait_for(LEASE | LOST, LEASE, 20000) ||
        authmode != WIFI_AUTH_WPA3_PSK || esp_wifi_sta_get_ap_info(&record) != ESP_OK ||
        (record.authmode != WIFI_AUTH_WPA3_PSK && record.authmode != WIFI_AUTH_WPA2_WPA3_PSK) ||
        esp_netif_get_ip_info(iface, &info) != ESP_OK || !info.ip.addr || !info.gw.addr ||
        ((info.ip.addr ^ info.gw.addr) & info.netmask.addr)) {
        return false;
    }
    printf("W3 LEASE %u\n", attempt);
    esp_ping_config_t ping = ESP_PING_DEFAULT_CONFIG();
    ping.count = PINGS;
    ping.interval_ms = 250;
    ping.timeout_ms = 1200;
    ping.interface = esp_netif_get_netif_impl_index(iface);
    ip_addr_set_ip4_u32(&ping.target_addr, info.gw.addr);
    esp_ping_callbacks_t cb = {.on_ping_end = ping_done};
    esp_ping_handle_t handle;
    if (esp_ping_new_session(&ping, &cb, &handle) != ESP_OK) {
        return false;
    }
    if (esp_ping_start(handle) != ESP_OK) {
        esp_ping_delete_session(handle);
        return false;
    }
    // Let the finite ping session finish even if the connection drops.
    if (!wait_for(DONE, DONE, 18000) || (xEventGroupGetBits(events) & LOST)) {
        return false;
    }
    printf("W3 REPLIES %u %u\n", attempt, replies);
    return replies == PINGS && esp_wifi_disconnect() == ESP_OK && wait_for(LOST, LOST, 3000);
}

static int read_char(int64_t deadline)
{
    uint8_t c;
    while (esp_timer_get_time() < deadline) {
        if (read(STDIN_FILENO, &c, 1) == 1) {
            return c;
        }
        vTaskDelay(1);
    }
    return -1;
}

static int read_byte(int64_t deadline)
{
    int value = 0;
    for (int i = 0; i < 2; ++i) {
        int c = read_char(deadline);
        if (c >= '0' && c <= '9') {
            value = 16 * value + c - '0';
        } else if (c >= 'a' && c <= 'f') {
            value = 16 * value + c - 'a' + 10;
        } else {
            return -1;
        }
    }
    return value;
}

static bool configure(wifi_config_t *cfg)
{
    int64_t deadline = esp_timer_get_time() + 30000000;
    int a = read_char(deadline), b = read_char(deadline);
    int channel = read_byte(deadline), name = read_byte(deadline), password = read_byte(deadline);
    if (a <= 0 || b <= 0 || channel < 0 || channel > 13 || name < 1 || name > 32 ||
        password < 1 || password > 63) {
        return false;
    }
    for (int i = 0; i < name + password; ++i) {
        int c = read_byte(deadline);
        if (c <= 0) {
            return false;
        }
        if (i < name) {
            cfg->sta.ssid[i] = c;
        } else {
            cfg->sta.password[i - name] = c;
        }
    }
    cfg->sta.channel = channel;
    cfg->sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    cfg->sta.pmf_cfg.required = true;
    cfg->sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    return read_char(deadline) == '\n' &&
           esp_wifi_set_country_code((const char[]){a, b, 0}, true) == ESP_OK &&
           esp_wifi_set_config(WIFI_IF_STA, cfg) == ESP_OK;
}

void app_main(void)
{
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    esp_log_level_set("*", ESP_LOG_NONE);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    events = xEventGroupCreate();
    iface = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(events && iface ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, event, NULL));
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    puts("W3 READY RAM 1");
    wifi_config_t cfg = {0};
    bool ok = configure(&cfg);
    for (size_t i = 0; i < sizeof(cfg); ++i) {
        ((volatile uint8_t *)&cfg)[i] = 0;
    }
    if (ok && esp_wifi_start() == ESP_OK) {
        ok = check_link(1) && check_link(2);
        ok = esp_wifi_stop() == ESP_OK && ok;
    } else {
        ok = false;
    }
    ok = esp_wifi_deinit() == ESP_OK && ok;
    esp_netif_destroy_default_wifi(iface);
    if (ok) {
        puts("W3 PASS");
    } else {
        printf("W3 FAIL %u\n", reason);
    }
}
