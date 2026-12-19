// SPDX-License-Identifier: MIT
// Two idle station interfaces. The serial protocol pairs the two boards.
// Only fixed test payloads are sent. No network profile is needed.
#include "esp_check.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if defined(CONFIG_CEDARMAC_STICKC_QUIET) || defined(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
#include "../main/m5stickc.h"
#endif
#ifdef CONFIG_CEDARMAC_IDF_API
#define BOARD "cedar"
#else
#define BOARD "idf"
#endif

enum { HOME = 6, HEADER = 24, MAX_BYTES = 1500 };
static uint8_t local[6], peer[6];
static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t marker[] = {127, 2, 0, 0, 'C', 'D', 'R'};
static uint8_t frame[MAX_BYTES];
static bool running, paired;

typedef struct {
    unsigned token, length, rate, sequence, channel, status;
} report_t;
static QueueHandle_t sent, received;

static const wifi_tx_rate_config_t rates[] = {
    {.phymode = WIFI_PHY_MODE_11B, .rate = WIFI_PHY_RATE_1M_L},
    {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_6M},
    {.phymode = WIFI_PHY_MODE_HT20, .rate = WIFI_PHY_RATE_MCS2_LGI},
    {.phymode = WIFI_PHY_MODE_HT20, .rate = WIFI_PHY_RATE_MCS3_SGI},
};

static unsigned sequence(const uint8_t *p)
{
    return (p[22] >> 4) | (p[23] << 4);
}

static void tx_done(const esp_80211_tx_info_t *info)
{
    report_t r = {.status = 2};
    if (info && info->ifidx == WIFI_IF_STA && info->data && info->src_addr && info->des_addr &&
        !memcmp(info->src_addr, local, 6) && !memcmp(info->des_addr, info->data + 4, 6) &&
        !memcmp(info->data + HEADER, marker, sizeof(marker))) {
        r = (report_t){
            .token = info->data[HEADER + sizeof(marker)], .length = info->data_len,
            .rate = info->rate, .sequence = sequence(info->data), .status = info->tx_status,
        };
    }
    xQueueSend(sent, &r, 0);
}

static void observe(void *data, wifi_promiscuous_pkt_type_t type)
{
    const wifi_promiscuous_pkt_t *packet = data;
    if (!packet || (type != WIFI_PKT_MGMT && type != WIFI_PKT_DATA)) {
        return;
    }
    const wifi_pkt_rx_ctrl_t *m = &packet->rx_ctrl;
    const uint8_t *p = packet->payload;
    if (m->rx_state || m->sig_len < HEADER + sizeof(marker) + 1 + 4 ||
        (p[0] != 0xd0 && p[0] != 8) || (p[1] & ~8) || memcmp(p + 10, peer, 6) ||
        (memcmp(p + 4, local, 6) && memcmp(p + 4, broadcast, 6)) ||
        memcmp(p + HEADER, marker, sizeof(marker))) {
        return;
    }
    report_t r = {
        .token = p[HEADER + sizeof(marker)], .length = m->sig_len - 4,
        .rate = !m->sig_mode ? m->rate : 16 + 8 * m->sgi + m->mcs,
        .sequence = sequence(p), .channel = m->channel,
    };
    for (size_t i = HEADER + sizeof(marker) + 1; i < r.length; ++i) {
        if (p[i] != (uint8_t)(i + r.token)) {
            r.status = 1;
            break;
        }
    }
    xQueueSend(received, &r, 0);
}

static esp_err_t stop(void)
{
    if (!running) {
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous(false), BOARD, "monitor");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_rx_cb(NULL), BOARD, "callback");
    ESP_RETURN_ON_ERROR(esp_wifi_register_80211_tx_cb(NULL), BOARD, "TX callback");
    ESP_RETURN_ON_ERROR(esp_wifi_stop(), BOARD, "stop");
    running = false;
    return ESP_OK;
}

static esp_err_t start(unsigned index)
{
    if (!paired || index >= sizeof(rates) / sizeof(rates[0])) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(stop(), BOARD, "restart");
    wifi_tx_rate_config_t cfg = rates[index];
    // The stock ESP32 build returns ESP_FAIL for the full configuration.
    // Exercise both setters on CedarMAC, use the rate-only setter on IDF.
#ifdef CONFIG_CEDARMAC_IDF_API
    if (index & 1) {
        ESP_RETURN_ON_ERROR(esp_wifi_config_80211_tx(WIFI_IF_STA, &cfg), BOARD, "rate");
    } else
#endif
    {
        ESP_RETURN_ON_ERROR(esp_wifi_config_80211_tx_rate(WIFI_IF_STA, cfg.rate), BOARD, "rate");
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), BOARD, "start");
    running = true;
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(HOME, WIFI_SECOND_CHAN_NONE), BOARD, "channel");
    ESP_RETURN_ON_ERROR(esp_wifi_register_80211_tx_cb(tx_done), BOARD, "TX callback");
    wifi_promiscuous_filter_t f = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA};
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_filter(&f), BOARD, "filter");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_rx_cb(observe), BOARD, "RX callback");
    return esp_wifi_set_promiscuous(true);
}

static void make_frame(unsigned token, size_t len, unsigned kind)
{
    memset(frame, 0, HEADER);
    frame[0] = kind == 2 ? 8 : 0xd0;
    memcpy(frame + 4, kind == 1 ? broadcast : peer, 6);
    memcpy(frame + 10, local, 6);
    memcpy(frame + 16, broadcast, 6);
    frame[22] = 0x10;
    frame[23] = 0x32;
    memcpy(frame + HEADER, marker, sizeof(marker));
    frame[HEADER + sizeof(marker)] = token;
    for (size_t i = HEADER + sizeof(marker) + 1; i < len; ++i) {
        frame[i] = (uint8_t)(i + token);
    }
}

static esp_err_t report(QueueHandle_t queue, unsigned token)
{
    report_t r;
    for (unsigned i = 0; i < 8; ++i) {
        if (xQueueReceive(queue, &r, pdMS_TO_TICKS(1800)) != pdTRUE) {
            break;
        }
        if (r.token == token || r.status == 2) {
            printf("WIRE FRAME %u %u %u %u %u %u\n", r.token, r.length, r.rate, r.sequence,
                   r.channel, r.status);
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t command(const char *line)
{
    if (!strcmp(line, "M")) {
        printf("WIRE MAC %02x%02x%02x%02x%02x%02x\n",
               local[0], local[1], local[2], local[3], local[4], local[5]);
        return ESP_OK;
    }
    if (line[0] == 'P' && !running && strlen(line) == 13 &&
        strspn(line + 1, "0123456789abcdef") == 12) {
        for (unsigned i = 0; i < 6; ++i) {
            unsigned octet;
            if (sscanf(line + 1 + 2 * i, "%2x", &octet) != 1) {
                return ESP_ERR_INVALID_ARG;
            }
            peer[i] = octet;
        }
        paired = !(peer[0] & 1) && memcmp(peer, local, 6) && memcmp(peer, (uint8_t[6]){0}, 6);
        return paired ? ESP_OK : ESP_ERR_INVALID_ARG;
    }
    unsigned token, kind, length;
    if (sscanf(line, "S %u", &kind) == 1) {
        return start(kind);
    }
    if (!running) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!strcmp(line, "Q")) {
        return stop();
    }
    if (sscanf(line, "R %u", &token) == 1) {
        return report(received, token);
    }
    if (sscanf(line, "T %u %u %u", &token, &length, &kind) == 3 &&
        token && token < 256 && length >= 32 && length <= MAX_BYTES && kind <= 2) {
        make_frame(token, length, kind);
        esp_err_t err = esp_wifi_80211_tx(WIFI_IF_STA, frame, length, kind != 1);
        // The driver owns a copy once the call returns.
        memset(frame, 0, length);
        return err == ESP_OK ? report(sent, token) : err;
    }
    return ESP_ERR_INVALID_ARG;
}

void app_main(void)
{
#if defined(CONFIG_CEDARMAC_STICKC_QUIET) || defined(CONFIG_CEDARMAC_PEER_STICKC_QUIET)
    ESP_ERROR_CHECK(stick_quiet(NULL));
#endif
    esp_log_level_set("wifi", ESP_LOG_WARN);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.nvs_enable = false;
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, local));
    sent = xQueueCreate(8, sizeof(report_t));
    received = xQueueCreate(8, sizeof(report_t));
    ESP_ERROR_CHECK(sent && received ? ESP_OK : ESP_ERR_NO_MEM);
    puts("WIRE READY " BOARD);
    char line[64];
    size_t used = 0;
    int64_t last = esp_timer_get_time();
    while (esp_timer_get_time() - last < 90000000) {
        char c;
        if (read(STDIN_FILENO, &c, 1) != 1) {
            vTaskDelay(1);
            continue;
        }
        if (c != '\r' && c != '\n') {
            if (used < sizeof(line)) {
                line[used++] = c;
            }
        } else if (used) {
            line[used < sizeof(line) ? used : 0] = 0;
            esp_err_t err = command(line);
            if (err != ESP_OK || !strchr("MRT", line[0])) {
                printf("WIRE STATUS %u\n", (unsigned)err);
            }
            used = 0;
            last = esp_timer_get_time();
        }
    }
    ESP_ERROR_CHECK(stop());
    ESP_ERROR_CHECK(esp_wifi_deinit());
    vQueueDelete(sent);
    vQueueDelete(received);
}
