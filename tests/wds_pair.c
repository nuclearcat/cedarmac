// SPDX-License-Identifier: MIT
// Two ESP32 radios. The station also runs two independent Ethernet
// netifs so this test exercises WDS without an external switch or PHY.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "cedarmac.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "ping/ping_sock.h"
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
#include "../main/m5stickc.h"
#endif

#if !defined(CONFIG_CEDARMAC_AP_WDS) || defined(CONFIG_LWIP_IP_FORWARD)
#error "Use tests/sdkconfig.wds.defaults, with IP forwarding disabled"
#endif

#define CHECK(expr) ESP_ERROR_CHECK((expr) ? ESP_OK : ESP_FAIL)
enum { CLIENTS = 2, PINGS = 5, ALL_IPS = 7, PING_DONE = 8, FAILED = 16 };
static EventGroupHandle_t events;
static uint8_t mac[CLIENTS + 1][6];
static esp_netif_t *radio, *wired[CLIENTS];
static uint32_t leases[CLIENTS + 1];
static QueueHandle_t frames;

typedef struct {
    uint8_t *bytes;
    size_t len;
    unsigned client;
    bool uplink;
} frame_t;

// Neither lwIP nor the Wi-Fi receive callback waits for the other task.
static esp_err_t queue_copy(unsigned client, const void *buffer, size_t len, bool uplink)
{
    frame_t f = {malloc(len), len, client, uplink};
    if (f.bytes) {
        memcpy(f.bytes, buffer, len);
        if (xQueueSend(frames, &f, 0)) {
            return ESP_OK;
        }
        free(f.bytes);
    }
    xEventGroupSetBits(events, FAILED);
    return ESP_ERR_NO_MEM;
}

static esp_err_t uplink(void *ctx, void *buffer, size_t len)
{
    return queue_copy((esp_netif_t **)ctx - wired, buffer, len, true);
}

static void downlink(void *ctx, const uint8_t *eth, size_t len)
{
    for (unsigned i = 0; i < CLIENTS; ++i) {
        if ((eth[0] & 1) || !memcmp(eth, mac[i + 1], 6)) {
            queue_copy(i, eth, len, false);
        }
    }
}

static void release(void *ctx, void *buffer)
{
    free(buffer);
}

static void forward(void *arg)
{
    frame_t f;
    while (xQueueReceive(frames, &f, portMAX_DELAY)) {
        if (f.uplink) {
            esp_err_t err = cedarmac_wds_transmit(f.bytes, f.len);
            free(f.bytes);
            if (err != ESP_OK) {
                xEventGroupSetBits(events, FAILED);
            }
        } else {
            // The Ethernet input function takes ownership, including on error.
            esp_netif_receive(wired[f.client], f.bytes, f.len, f.bytes);
        }
    }
}

static void attach_clients(void)
{
    frames = xQueueCreate(16, sizeof(frame_t));
    CHECK(frames);
    cedarmac_wds_config_t cfg = {.count = CLIENTS, .receive = downlink};
    for (unsigned i = 0; i < CLIENTS; ++i) {
        esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_ETH();
        base.if_key = i ? "TEST_ETH_2" : "TEST_ETH_1";
        base.if_desc = i ? "client2" : "client1";
        base.route_prio = 5 + i;
        esp_netif_driver_ifconfig_t driver = {
            .handle = &wired[i], .transmit = uplink, .driver_free_rx_buffer = release,
        };
        esp_netif_config_t net = {
            .base = &base, .driver = &driver, .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
        };
        wired[i] = esp_netif_new(&net);
        CHECK(wired[i]);
        ESP_ERROR_CHECK(esp_netif_set_mac(wired[i], mac[i + 1]));
        memcpy(cfg.clients[i], mac[i + 1], 6);
    }
    CHECK(xTaskCreate(forward, "wired", 4096, NULL, 5, NULL) == pdPASS);
    ESP_ERROR_CHECK(cedarmac_wds_configure(&cfg));
}

static void address(void *ctx, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_ASSIGNED_IP_TO_CLIENT) {
        const ip_event_assigned_ip_to_client_t *e = data;
        for (unsigned i = 0; i <= CLIENTS; ++i) {
            if (!memcmp(e->mac, mac[i], 6)) {
                leases[i] = e->ip.addr;
                xEventGroupSetBits(events, 1u << i);
            }
        }
    } else if (id == IP_EVENT_ETH_GOT_IP || id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = data;
        for (unsigned i = 0; i <= CLIENTS; ++i) {
            if (e->esp_netif == (i ? wired[i - 1] : radio)) {
                leases[i] = e->ip_info.ip.addr;
                xEventGroupSetBits(events, 1u << i);
            }
        }
    }
}

static void wait_for(unsigned bits)
{
    EventBits_t got = xEventGroupWaitBits(events, bits, pdTRUE, pdTRUE, pdMS_TO_TICKS(25000));
    CHECK((got & (bits | FAILED)) == bits);
}

static void ping_done(esp_ping_handle_t session, void *arg)
{
    uint32_t replies;
    ESP_ERROR_CHECK(esp_ping_get_profile(session, ESP_PING_PROF_REPLY, &replies, sizeof(replies)));
    ESP_ERROR_CHECK(esp_ping_delete_session(session));
    if (replies != PINGS) {
        xEventGroupSetBits(events, FAILED);
    }
    xEventGroupSetBits(events, PING_DONE);
}

static void ping(esp_netif_t *net, uint32_t target)
{
    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.interface = esp_netif_get_netif_impl_index(net);
    cfg.count = PINGS;
    cfg.interval_ms = 350;
    ip_addr_set_ip4_u32(&cfg.target_addr, target);
    esp_ping_callbacks_t cb = {.on_ping_end = ping_done};
    esp_ping_handle_t session;
    ESP_ERROR_CHECK(esp_ping_new_session(&cfg, &cb, &session));
    ESP_ERROR_CHECK(esp_ping_start(session));
    wait_for(PING_DONE);
}

static char read_byte(void)
{
    char c;
    while (read(STDIN_FILENO, &c, 1) != 1) {
        vTaskDelay(1);
    }
    return c;
}

static void cycle(bool ap)
{
    if (ap) {
        wait_for(ALL_IPS);
        CHECK(read_byte() == 'g');
    } else {
        ESP_ERROR_CHECK(esp_wifi_connect());
        wait_for(1);
        for (unsigned i = 0; i < CLIENTS; ++i) {
            esp_netif_action_start(wired[i], NULL, 0, NULL);
            esp_netif_action_connected(wired[i], NULL, 0, NULL);
            wait_for(2u << i);
        }
        puts("WDS LEASES");
    }
    esp_netif_ip_info_t info;
    ESP_ERROR_CHECK(esp_netif_get_ip_info(radio, &info));
    for (unsigned i = 0; i <= CLIENTS; ++i) {
        CHECK(leases[i] && leases[i] != (ap ? info.ip.addr : info.gw.addr));
        for (unsigned j = 0; j < i; ++j) {
            CHECK(leases[j] != leases[i]);
        }
        if (ap) {
            ping(radio, leases[i]);
        } else {
            ping(i ? wired[i - 1] : radio, info.gw.addr);
        }
    }
    puts("WDS PASS");
}

static void time_limit(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(100000));
    esp_restart();
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_NONE);
    setvbuf(stdout, NULL, _IONBF, 0);
#ifdef CONFIG_CEDARMAC_STICKC_QUIET
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    puts("WDS READY");
    char role = read_byte();
    CHECK(role == 'A' || role == 'S');
    bool ap = role == 'A';
    CHECK(xTaskCreate(time_limit, "limit", 2048, NULL, 2, NULL) == pdPASS);
    char code[41] = {0};
    for (unsigned i = 0; i < 40; ++i) {
        code[i] = read_byte();
        CHECK(code[i] && strchr("0123456789abcdef", code[i]));
    }
    char network[9] = {0};
    memcpy(network, code, 8);
    uint32_t seed = strtoul(network, NULL, 16);
    for (unsigned i = 0; i <= CLIENTS; ++i) {
        mac[i][0] = 2;
        memcpy(mac[i] + 1, &seed, 4);
        mac[i][5] = i + 1;
    }
    events = xEventGroupCreate();
    CHECK(events);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    radio = ap ? esp_netif_create_default_wifi_ap() : esp_netif_create_default_wifi_sta();
    CHECK(radio);
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    init.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, address, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(ap ? WIFI_MODE_AP : WIFI_MODE_STA));
    wifi_config_t cfg = {0};
    if (ap) {
        snprintf((char *)cfg.ap.ssid, sizeof(cfg.ap.ssid), "wds-%s", network);
        memcpy(cfg.ap.password, code + 8, 32);
        cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
        cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        cfg.ap.channel = 6;
        cfg.ap.max_connection = 1;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &cfg));
        cedarmac_ap_wds_config_t map = {.count = CLIENTS};
        for (unsigned i = 0; i < CLIENTS; ++i) {
            memcpy(map.routes[i].station, mac[0], 6);
            memcpy(map.routes[i].client, mac[i + 1], 6);
        }
        ESP_ERROR_CHECK(cedarmac_ap_wds_configure(&map));
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_mac(WIFI_IF_STA, mac[0]));
        snprintf((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), "wds-%s", network);
        memcpy(cfg.sta.password, code + 8, 32);
        cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
        cfg.sta.channel = 6;
        ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
        attach_clients();
    }
    ESP_ERROR_CHECK(esp_wifi_start());
    if (ap) {
        puts("WDS AP");
        cycle(true);
        cycle(true);
    } else {
        ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
        cycle(false);
        CHECK(read_byte() == 'q');
        ESP_ERROR_CHECK(esp_wifi_disconnect());
        puts("WDS LEFT");
    }
}
