// SPDX-License-Identifier: MIT
// The same test application runs over either implementation of esp_now.h.
// Bind one unicast test peer from USB. Optionally test clear broadcast
// with the same pair of boards. No credentials in flash.
#include "endpoint.h"
#include "esp_event.h"
#include "esp_now.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#ifdef CONFIG_CEDARMAC_CSI
#include "../../csi_check.h"
static bool checking_csi;
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    uint8_t src[6], dest[6];
    bool sent, valid;
    unsigned len, id, rate;
#ifdef CEDARMAC_NOW_PING_PEER
    uint8_t ping[12];
#endif
#ifdef CONFIG_CEDARMAC_CSI
    unsigned csi;
#endif
} event_t;

typedef struct {
    bool tx;
    uint8_t id, channel;
    unsigned status;
} visit_t;

static QueueHandle_t reports, visits, intervals;
static visit_t operation;
static bool visiting, await_interval;
static const uint8_t broadcast[6] = {255, 255, 255, 255, 255, 255};
static uint8_t peer[6];
static bool paired, pending, encrypted, group;
static wifi_interface_t role;

// Test only a small set of representative one-stream rates. The receive
// side reports what the radio observed, independent of our TX settings.
static esp_now_rate_config_t rates[] = {
    {.phymode = WIFI_PHY_MODE_11B, .rate = WIFI_PHY_RATE_1M_L},
    {.phymode = WIFI_PHY_MODE_11G, .rate = WIFI_PHY_RATE_6M},
    {.phymode = WIFI_PHY_MODE_HT20, .rate = WIFI_PHY_RATE_MCS0_LGI},
    {.phymode = WIFI_PHY_MODE_HT20, .rate = WIFI_PHY_RATE_MCS0_SGI},
};

static unsigned rate_index(const wifi_pkt_rx_ctrl_t *rx)
{
    if (rx && rx->sig_mode == 0) {
        return rx->rate == WIFI_PHY_RATE_1M_L ? 0 : rx->rate == WIFI_PHY_RATE_6M ? 1 : 4;
    }
    return rx && rx->sig_mode == 1 && !rx->cwb && !rx->mcs ? 2 + rx->sgi : 4;
}

static uint8_t pattern(unsigned id, unsigned i)
{
    return id ^ (37 * i) ^ (i >> 8);
}

static void received(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    if (!info || !info->src_addr || !info->des_addr || !data ||
        len < 1 || len > ESP_NOW_MAX_DATA_LEN_V2) {
        return;
    }
    event_t event = {.len = len, .id = data[0], .valid = true, .rate = rate_index(info->rx_ctrl)};
#ifdef CONFIG_CEDARMAC_CSI
    event.csi = test_csi_result(info);
#endif
    memcpy(event.src, info->src_addr, 6);
    memcpy(event.dest, info->des_addr, 6);
#ifdef CEDARMAC_NOW_PING_PEER
    if (len == sizeof(event.ping) && !memcmp(data, "PING", 4)) {
        memcpy(event.ping, data, sizeof(event.ping));
    }
#endif
    for (unsigned i = 0; i < event.len; ++i) {
        if (data[i] != pattern(event.id, i)) {
            event.valid = false;
            break;
        }
    }
    xQueueSend(reports, &event, 0);
}

static void sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    event_t event = {.sent = true, .valid = status == ESP_NOW_SEND_SUCCESS};
    if (info && info->des_addr) {
        memcpy(event.dest, info->des_addr, 6);
    }
    xQueueSend(reports, &event, 0);
}

static int digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

static bool decode(const char *s, uint8_t *out, unsigned len)
{
    for (unsigned i = 0; i < len; ++i) {
        int hi = digit(*s++), lo = digit(*s++);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (hi << 4) | lo;
    }
    return true;
}

static void erase(void *buf, size_t len)
{
    volatile uint8_t *p = buf;
    while (len--) {
        *p++ = 0;
    }
}

static esp_err_t bind_peer(const char *s)
{
    esp_now_peer_info_t p = {.ifidx = role};
    size_t len = strlen(s);
    if ((len != 12 && len != 76) || !decode(s, p.peer_addr, 6) || (p.peer_addr[0] & 1) ||
        !memcmp(p.peer_addr, (uint8_t[6]){0}, 6) || (paired && memcmp(peer, p.peer_addr, 6))) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    if (len == 76) {
        uint8_t pmk[16];
        p.encrypt = true;
        err = decode(s + 12, pmk, 16) && decode(s + 44, p.lmk, 16)
                  ? esp_now_set_pmk(pmk) : ESP_ERR_INVALID_ARG;
        erase(pmk, sizeof(pmk));
    }
    if (err == ESP_OK) {
        err = paired ? esp_now_mod_peer(&p) : esp_now_add_peer(&p);
    }
    if (err == ESP_OK) {
        memcpy(peer, p.peer_addr, 6);
        paired = true;
        encrypted = p.encrypt;
    }
    erase(&p, sizeof(p));
    return err;
}

static esp_err_t set_broadcast(bool enable)
{
    if (encrypted || group == enable) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_now_peer_info_t p = {.ifidx = role};
    memcpy(p.peer_addr, broadcast, 6);
    esp_err_t err = enable ? esp_now_add_peer(&p) : esp_now_del_peer(broadcast);
    if (err != ESP_OK) {
        return err;
    }
    group = enable;
    esp_now_peer_num_t count;
    err = esp_now_get_peer_num(&count);
    if (err == ESP_OK && (count.total_num != 1 + enable || count.encrypt_num ||
                          !esp_now_is_peer_exist(peer) || esp_now_is_peer_exist(broadcast) != enable)) {
        return ESP_ERR_INVALID_STATE;
    }
    return err;
}

static esp_err_t set_test_oui(char setting)
{
    uint8_t test[3] = {2, 0, 1}, value[3];
    uint8_t standard[3] = {0x18, 0xfe, 0x34};
    uint8_t *expected = setting == '1' ? test : standard;
    esp_err_t err = esp_now_set_user_oui(setting == '0' ? NULL : expected);
    if (err == ESP_OK) {
        err = esp_now_get_user_oui(value);
    }
    if (err == ESP_OK && memcmp(value, expected, 3)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return err;
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == WIFI_EVENT_CONNECTIONLESS_MODULE_WAKE_INTERVAL_START) {
        // Report only fresh starts requested by the host. A full serial
        // queue must never stall the event loop or the next interval.
        uint32_t now = esp_timer_get_time();
        xQueueOverwrite(intervals, &now);
    } else if (id == WIFI_EVENT_ROC_DONE) {
        const wifi_event_roc_done_t *e = data;
        visit_t result = {false, e->op_id, e->channel, e->status};
        xQueueSend(visits, &result, 0);
    } else if (id == WIFI_EVENT_ACTION_TX_STATUS) {
        const wifi_event_action_tx_status_t *e = data;
        visit_t result = {true, e->op_id, e->channel, e->status};
        xQueueSend(visits, &result, 0);
    }
}

static esp_err_t visit(bool tx, bool cancel, uint8_t channel, unsigned token, unsigned len)
{
    if (!channel || channel > 11 || visiting != cancel || (tx && len > ESP_NOW_MAX_DATA_LEN_V2)) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err;
    uint8_t id;
    if (tx) {
        esp_now_switch_channel_t *r = calloc(1, sizeof(*r) + len);
        if (!r) {
            return ESP_ERR_NO_MEM;
        }
        r->type = cancel ? WIFI_OFFCHAN_TX_CANCEL : WIFI_OFFCHAN_TX_REQ;
        r->channel = channel;
        r->op_id = cancel ? operation.id : 0;
        r->wait_time_ms = 850;
        memcpy(r->dest_mac, peer, 6);
        r->data_len = len;
        for (unsigned i = 0; i < len; ++i) {
            r->data[i] = pattern(token, i);
        }
        err = esp_now_switch_channel_tx(r);
        id = r->op_id;
        erase(r, sizeof(*r) + len);
        free(r);
        pending = !cancel && err == ESP_OK;
    } else {
        esp_now_remain_on_channel_t r = {
            .type = cancel ? WIFI_ROC_CANCEL : WIFI_ROC_REQ, .channel = channel,
            .wait_time_ms = 850, .op_id = cancel ? operation.id : 0,
        };
        err = esp_now_remain_on_channel(&r);
        id = r.op_id;
    }
    if (err == ESP_OK && !cancel) {
        operation = (visit_t){tx, id, channel, 0};
        visiting = true;
    }
    return err;
}

static esp_err_t visit_end(bool cancelled)
{
    visit_t e;
    if (!visiting || xQueueReceive(visits, &e, pdMS_TO_TICKS(1500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    visiting = false;
    unsigned expected = operation.tx ?
        (cancelled ? WIFI_ACTION_TX_OP_CANCELLED : WIFI_ACTION_TX_DURATION_COMPLETED) :
        (cancelled ? WIFI_ROC_FAIL : WIFI_ROC_DONE);
    return e.tx == operation.tx && e.id == operation.id && e.channel == operation.channel &&
           e.status == expected ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t command(const char *s, test_tune_t tune)
{
    if (pending) {
        return ESP_ERR_INVALID_STATE;
    }
#ifdef CEDARMAC_NOW_CHECKS
    if (*s == 'Y' && s[1] && !s[2] && !group) {
        return now_test_check(s[1], paired && encrypted ? peer : NULL, sent);
    }
#endif
    if (!group && *s == 'B') {
        return bind_peer(s + 1);
    }
    if (!paired && tune && *s == 'C' && strlen(s) == 3) {
        uint8_t channel;
        if (!decode(s + 1, &channel, 1) || channel < 1 || channel > 11) {
            return ESP_ERR_INVALID_ARG;
        }
        return tune(channel);
    }
    if (!paired) {
        return ESP_ERR_INVALID_STATE;
    }
    if (*s == 'W' && strlen(s) == 9) {
        uint8_t f[4];
        if (!decode(s + 1, f, sizeof(f))) {
            return ESP_ERR_INVALID_ARG;
        }
        await_interval = false;
        esp_err_t err = esp_now_set_wake_window((f[2] << 8) | f[3]);
        return err == ESP_OK ? esp_wifi_connectionless_module_set_wake_interval(
                                   (f[0] << 8) | f[1]) : err;
    }
    if (!strcmp(s, "A")) {
        xQueueReset(intervals);
        await_interval = true;
        return ESP_OK;
    }
    if (!strcmp(s, "G1") || !strcmp(s, "G0")) {
        return set_broadcast(s[1] == '1');
    }
    if (group && *s != 'T') {
        return ESP_ERR_INVALID_STATE;
    }
    if (*s == 'V' && strlen(s) == 3) {
        uint8_t channel;
        return decode(s + 1, &channel, 1) ? visit(false, false, channel, 0, 0) : ESP_ERR_INVALID_ARG;
    }
    if (*s == 'S' && strlen(s) == 9) {
        uint8_t f[4];
        if (!decode(s + 1, f, sizeof(f)) || !(f[2] || f[3])) {
            return ESP_ERR_INVALID_ARG;
        }
        return visit(true, false, f[0], f[1], (f[2] << 8) | f[3]);
    }
    if (!strcmp(s, "X")) {
        return visit(operation.tx, true, operation.channel, 0, 1);
    }
    if (!strcmp(s, "E0") || !strcmp(s, "E1")) {
        return visit_end(s[1] == '1');
    }
    if (*s == 'O' && strlen(s) == 2 && s[1] >= '0' && s[1] <= '2') {
        return set_test_oui(s[1]);
    }
#ifdef CONFIG_CEDARMAC_CSI
    if (*s == 'I' && strlen(s) == 2 && s[1] >= '0' && s[1] <= '4') {
        checking_csi = true;
        return test_csi_mode(s[1] - '0');
    }
#endif
    if (*s == 'R' && strlen(s) == 2 && s[1] >= '0' && s[1] <= '3') {
        return esp_now_set_peer_rate_config(peer, &rates[s[1] - '0']);
    }
    if (!strcmp(s, "D")) {
#ifdef CONFIG_CEDARMAC_CSI
        if (checking_csi) {
            test_csi_mode(0);
            checking_csi = false;
        }
#endif
        esp_err_t err = esp_now_del_peer(peer);
        if (err == ESP_OK) {
            paired = false;
        }
        return err;
    }
    if (*s == 'T' && strlen(s) == 7) {
        uint8_t fields[3];
        if (!decode(s + 1, fields, 3)) {
            return ESP_ERR_INVALID_ARG;
        }
        static uint8_t data[ESP_NOW_MAX_DATA_LEN_V2];
        unsigned len = (fields[1] << 8) | fields[2];
        if (!len || len > sizeof(data)) {
            return ESP_ERR_INVALID_ARG;
        }
        for (unsigned i = 0; i < len; ++i) {
            data[i] = pattern(fields[0], i);
        }
        esp_err_t err = esp_now_send(group ? broadcast : peer, data, len);
        pending = err == ESP_OK;
        return err;
    }
    return ESP_ERR_INVALID_ARG;
}

void now_test_endpoint(const char *name, const uint8_t local[6], unsigned channel,
                       wifi_interface_t iface, test_tune_t tune)
{
    role = iface;
    reports = xQueueCreate(12, sizeof(event_t));
    visits = xQueueCreate(4, sizeof(visit_t));
    intervals = xQueueCreate(1, sizeof(uint32_t));
    ESP_ERROR_CHECK(reports && visits && intervals ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_now_init());
    ESP_ERROR_CHECK(esp_now_register_recv_cb(received));
    ESP_ERROR_CHECK(esp_now_register_send_cb(sent));
#ifdef CEDARMAC_NOW_PING_PEER
    // Optional bench responder for the OpenWrt tool. Keep all peer and
    // transmit state in this task, including sends without a MAC ACK.
    ESP_ERROR_CHECK(bind_peer(CEDARMAC_NOW_PING_PEER));
    bool replying = false;
#endif
    uint32_t version;
    ESP_ERROR_CHECK(esp_now_get_version(&version));
    printf("PAIR READY %s %u %u ", name, (unsigned)version, channel);
    for (unsigned i = 0; i < 6; ++i) {
        printf("%02x", local[i]);
    }
    puts("");
    char line[88];
    size_t used = 0;
    for (;;) {
        uint32_t stamp;
        if (await_interval && xQueueReceive(intervals, &stamp, 0)) {
            await_interval = false;
            printf("PAIR AWAKE %u\n", (unsigned)stamp);
        }
        event_t ev;
        while (xQueueReceive(reports, &ev, 0) == pdTRUE) {
            if (ev.sent && pending) {
                pending = false;
#ifdef CEDARMAC_NOW_PING_PEER
                if (replying) {
                    replying = false;
                    continue;
                }
#endif
                ev.valid &= !memcmp(ev.dest, group ? broadcast : peer, 6);
                printf("PAIR TX %u\n", ev.valid);
            } else if (!ev.sent && paired && !memcmp(ev.src, peer, 6)) {
#ifdef CEDARMAC_NOW_PING_PEER
                if (ev.ping[0] && !encrypted && !group && !memcmp(ev.dest, local, 6)) {
                    if (!pending) {
                        ev.ping[1] = 'O';
                        replying = esp_now_send(peer, ev.ping, sizeof(ev.ping)) == ESP_OK;
                        pending = replying;
                    }
                    continue;
                }
#endif
                ev.valid &= !memcmp(ev.dest, group ? broadcast : local, 6);
                printf("PAIR RX %u %u %u %u", ev.valid, ev.id, ev.len, ev.rate);
#ifdef CONFIG_CEDARMAC_CSI
                if (checking_csi) {
                    printf(" %u", ev.csi);
                }
#endif
                puts("");
            }
        }
        char c;
        while (read(STDIN_FILENO, &c, 1) == 1) {
            if (c == '\n' || c == '\r') {
                if (used) {
                    esp_err_t err = ESP_ERR_INVALID_SIZE;
                    if (used < sizeof(line)) {
                        line[used] = 0;
                        err = command(line, tune);
                    }
                    erase(line, sizeof(line));
                    printf("PAIR COMMAND %u\n", (unsigned)err);
                    used = 0;
                }
            } else if (used < sizeof(line)) {
                line[used++] = c;
            }
        }
        fflush(stdout);
        vTaskDelay(1);
    }
}
