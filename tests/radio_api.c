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
#include <stdlib.h>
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
    int rssi, noise;
    unsigned retry;
    uint32_t elapsed;
} report_t;
static QueueHandle_t sent, received, actions, events;
// Optional measurements cover only the numbered test frames. Read the
// reports between submissions so the receiver can count verified copies.
static report_t last_rx, last_tx;
static _Atomic uint32_t submitted;
static _Atomic unsigned overflows;

typedef struct {
    unsigned kind, id, status, channel, context;
} event_t;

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

static int rx_action(uint8_t *header, uint8_t *body, size_t len, uint8_t channel)
{
    if (!header || !body || len <= sizeof(marker) || header[0] != 0xd0 ||
        memcmp(header + 10, peer, 6) || memcmp(body, marker, sizeof(marker))) {
        return 0;
    }
    report_t r = {
        .token = body[sizeof(marker)], .length = len,
        .sequence = sequence(header), .channel = channel,
    };
    for (size_t i = sizeof(marker) + 1; i < len; ++i) {
        if (body[i] != (uint8_t)(HEADER + i + r.token)) {
            r.status = 1;
            break;
        }
    }
    xQueueSend(actions, &r, 0);
    return 0;
}

static unsigned context_id(uint32_t context)
{
    return !context ? 0 : context == (uint32_t)(uintptr_t)rx_action ? 1 : 2;
}

static void roc_done(uint32_t context, uint8_t id, wifi_roc_done_status_t status)
{
    event_t e = {1, id, status, 0, context_id(context)};
    xQueueSend(events, &e, 0);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_ROC_DONE) {
        const wifi_event_roc_done_t *r = data;
        event_t e = {0, r->op_id, r->status, r->channel, context_id(r->context)};
        xQueueSend(events, &e, 0);
    } else if (id == WIFI_EVENT_ACTION_TX_STATUS) {
        const wifi_event_action_tx_status_t *r = data;
        event_t e = {r->ifx == WIFI_IF_STA ? 2 : 3, r->op_id, r->status, r->channel,
                     context_id(r->context)};
        xQueueSend(events, &e, 0);
    }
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
    r.elapsed = (uint32_t)esp_timer_get_time() - submitted;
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
        .rssi = m->rssi, .noise = m->noise_floor, .retry = !!(p[1] & 8),
    };
    for (size_t i = HEADER + sizeof(marker) + 1; i < r.length; ++i) {
        if (p[i] != (uint8_t)(i + r.token)) {
            r.status = 1;
            break;
        }
    }
    if (xQueueSend(received, &r, 0) != pdTRUE) {
        ++overflows;
    }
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

static esp_err_t set_rate(unsigned index, bool full)
{
    if (!paired || index >= sizeof(rates) / sizeof(rates[0])) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_tx_rate_config_t cfg = rates[index];
    return full ? esp_wifi_config_80211_tx(WIFI_IF_STA, &cfg) :
                  esp_wifi_config_80211_tx_rate(WIFI_IF_STA, cfg.rate);
}

static esp_err_t begin(bool receive)
{
    if (!paired || running) {
        return ESP_ERR_INVALID_STATE;
    }
    ESP_RETURN_ON_ERROR(esp_wifi_start(), BOARD, "start");
    running = true;
    ESP_RETURN_ON_ERROR(esp_wifi_set_channel(HOME, WIFI_SECOND_CHAN_NONE), BOARD, "channel");
    ESP_RETURN_ON_ERROR(esp_wifi_register_80211_tx_cb(tx_done), BOARD, "TX callback");
    if (!receive) {
        return ESP_OK;
    }
    overflows = 0;
    wifi_promiscuous_filter_t f = {.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA};
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_filter(&f), BOARD, "filter");
    ESP_RETURN_ON_ERROR(esp_wifi_set_promiscuous_rx_cb(observe), BOARD, "RX callback");
    return esp_wifi_set_promiscuous(true);
}

static esp_err_t start(unsigned index)
{
    if (!paired || index >= sizeof(rates) / sizeof(rates[0])) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(stop(), BOARD, "restart");
    // Before start, the stock ESP32 build rejects the full setter.
    // Exercise both setters on CedarMAC, use the rate-only setter on IDF.
    bool full = false;
#ifdef CONFIG_CEDARMAC_IDF_API
    full = index & 1;
#endif
    ESP_RETURN_ON_ERROR(set_rate(index, full), BOARD, "rate");
    return begin(true);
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
            if (queue == received) {
                last_rx = r;
            } else if (queue == sent) {
                last_tx = r;
            }
            printf("WIRE FRAME %u %u %u %u %u %u\n", r.token, r.length, r.rate, r.sequence,
                   r.channel, r.status);
            return ESP_OK;
        }
    }
    return ESP_ERR_TIMEOUT;
}

static esp_err_t operation(esp_err_t err, unsigned id)
{
    if (err == ESP_OK) {
        printf("WIRE OP %u\n", id);
    }
    return err;
}

static esp_err_t send_action(unsigned token, unsigned length, unsigned channel,
                             unsigned duration, unsigned flags)
{
    if (!token || token > 255 || length < 32 || length > MAX_BYTES || channel > 11) {
        return ESP_ERR_INVALID_ARG;
    }
    wifi_action_tx_req_t *r = calloc(1, sizeof(*r) + length - HEADER);
    if (!r) {
        return ESP_ERR_NO_MEM;
    }
    r->ifx = WIFI_IF_STA;
    r->type = WIFI_OFFCHAN_TX_REQ;
    r->channel = channel;
    r->wait_time_ms = duration;
    r->no_ack = flags & 1;
    r->rx_cb = rx_action;
    memcpy(r->dest_mac, flags & 2 ? broadcast : peer, 6);
    make_frame(token, length, 0);
    r->data_len = length - HEADER;
    memcpy(r->data, frame + HEADER, r->data_len);
    esp_err_t err = esp_wifi_action_tx_req(r);
    unsigned id = r->op_id;
    memset(r, 0, sizeof(*r) + length - HEADER);
    free(r);
    return operation(err, id);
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
    if (!strcmp(line, "B")) {
        // Start an idle sender with no new rate request or receive filter.
        return begin(false);
    }
    // Exercise the same four presets without restarting the interface.
    if (sscanf(line, "F %u", &kind) == 1 || sscanf(line, "L %u", &kind) == 1) {
        return set_rate(kind, line[0] == 'F');
    }
    if (!running) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!strcmp(line, "Q")) {
        return stop();
    }
    unsigned channel, duration, flags, id;
    if (sscanf(line, "C %u", &channel) == 1 && channel > 0 && channel <= 11) {
        return esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE);
    }
    if (sscanf(line, "D %u", &token) == 1 && token && token == last_rx.token) {
        // The host has already read the first copy and the sender's final
        // callback. Reject mismatched extra records or an incomplete count.
        unsigned copies = 1;
        unsigned retries = last_rx.retry;
        report_t r;
        while (xQueueReceive(received, &r, 0) == pdTRUE) {
            if (r.token != token || r.status || r.sequence != last_rx.sequence ||
                r.length != last_rx.length || r.rate != last_rx.rate || r.channel != last_rx.channel) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            ++copies;
            retries += r.retry;
        }
        if (overflows) {
            return ESP_ERR_NO_MEM;
        }
        printf("WIRE RX %u %u %u %d %d\n", last_rx.token, copies, retries, last_rx.rssi, last_rx.noise);
        last_rx = (report_t){0};
        return ESP_OK;
    }
    if (sscanf(line, "H %u", &token) == 1 && token && token == last_tx.token) {
        printf("WIRE DONE %u %u\n", token, (unsigned)last_tx.elapsed);
        return ESP_OK;
    }
    unsigned cap;
    if (sscanf(line, "W %u", &cap) == 1 && (cap == 0 || cap == 8 || cap == 32 || cap == 48)) {
        if (cap) {
            ESP_RETURN_ON_ERROR(esp_wifi_set_max_tx_power(cap), BOARD, "TX power");
        }
        int8_t power;
        ESP_RETURN_ON_ERROR(esp_wifi_get_max_tx_power(&power), BOARD, "TX power");
        printf("WIRE POWER %d\n", power);
        return ESP_OK;
    }
    if (!strcmp(line, "I")) {
        return esp_wifi_set_promiscuous(false);
    }
    if (!strcmp(line, "G")) {
        uint8_t primary, home;
        wifi_second_chan_t second = WIFI_SECOND_CHAN_NONE, secondary = WIFI_SECOND_CHAN_NONE;
        ESP_RETURN_ON_ERROR(esp_wifi_get_channel(&primary, &second), BOARD, "current");
        ESP_RETURN_ON_ERROR(esp_wifi_get_home_channel(&home, &secondary), BOARD, "home");
        printf("WIRE CHANNEL %u %u %u %u\n", primary, second, home, secondary);
        return ESP_OK;
    }
    if (sscanf(line, "O %u %u %u", &channel, &duration, &flags) == 3 && channel <= 11) {
        wifi_roc_req_t roc = {
            .ifx = WIFI_IF_STA, .type = WIFI_ROC_REQ, .channel = channel,
            .wait_time_ms = duration, .rx_cb = rx_action, .allow_broadcast = !!(flags & 2),
            .done_cb = flags & 1 ? roc_done : NULL,
        };
        esp_err_t err = esp_wifi_remain_on_channel(&roc);
        return operation(err, roc.op_id);
    }
    if (sscanf(line, "A %u %u %u %u %u", &token, &length, &channel, &duration, &flags) == 5) {
        return send_action(token, length, channel, duration, flags);
    }
    if (sscanf(line, "X %u %u %u", &kind, &id, &channel) == 3 && id <= 255 && channel <= 11) {
        if (kind == 0) {
            wifi_roc_req_t roc = {.ifx = WIFI_IF_STA, .type = WIFI_ROC_CANCEL, .op_id = id};
            return esp_wifi_remain_on_channel(&roc);
        }
        wifi_action_tx_req_t action = {
            .ifx = WIFI_IF_STA, .type = WIFI_OFFCHAN_TX_CANCEL, .op_id = id,
            .channel = channel, .wait_time_ms = 1,
        };
        memcpy(action.dest_mac, peer, 6);
        return esp_wifi_action_tx_req(&action);
    }
    if (!strcmp(line, "E")) {
        event_t e;
        if (xQueueReceive(events, &e, pdMS_TO_TICKS(2300)) != pdTRUE) {
            return ESP_ERR_TIMEOUT;
        }
        printf("WIRE EVENT %u %u %u %u %u\n", e.kind, e.id, e.status, e.channel, e.context);
        return ESP_OK;
    }
    if (sscanf(line, "V %u", &token) == 1) {
        return report(actions, token);
    }
    if (sscanf(line, "R %u", &token) == 1) {
        return report(received, token);
    }
    if (sscanf(line, "T %u %u %u", &token, &length, &kind) == 3 &&
        token && token < 256 && length >= 32 && length <= MAX_BYTES && kind <= 2) {
        make_frame(token, length, kind);
        submitted = esp_timer_get_time();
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
    actions = xQueueCreate(8, sizeof(report_t));
    events = xQueueCreate(8, sizeof(event_t));
    ESP_ERROR_CHECK(sent && received && actions && events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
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
            if (err != ESP_OK || !strchr("MRTGOAEVDHW", line[0])) {
                printf("WIRE STATUS %u\n", (unsigned)err);
            }
            used = 0;
            last = esp_timer_get_time();
        }
    }
    ESP_ERROR_CHECK(stop());
    ESP_ERROR_CHECK(esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event));
    ESP_ERROR_CHECK(esp_wifi_deinit());
    vQueueDelete(sent);
    vQueueDelete(received);
    vQueueDelete(actions);
    vQueueDelete(events);
}
