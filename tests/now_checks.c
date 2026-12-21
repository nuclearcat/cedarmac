// SPDX-License-Identifier: MIT
// USB-only paired test. Never send to the filler entries.
#include "espnow_peer/main/endpoint.h"
#include "cedarmac_now.h"
#include "esp_check.h"
#include "esp_mac.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    enum { SENT, DETAIL, SEARCH } kind;
    uint8_t addr[6];
    unsigned status, channel;
    cedarmac_now_report_t report;
} result_t;

static QueueHandle_t results;
static uint8_t offline[6];

static void sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    result_t r = {.kind = SENT, .status = status};
    if (info && info->des_addr) {
        memcpy(r.addr, info->des_addr, sizeof(r.addr));
    }
    xQueueSend(results, &r, 0);
}

static void report(const cedarmac_now_report_t *detail)
{
    result_t r = {.kind = DETAIL, .report = *detail};
    xQueueSend(results, &r, 0);
}

static void found(cedarmac_now_search_status_t status, uint8_t channel)
{
    result_t r = {.kind = SEARCH, .status = status, .channel = channel};
    xQueueSend(results, &r, 0);
}

static bool receive(result_t *r)
{
    return xQueueReceive(results, r, pdMS_TO_TICKS(1500)) == pdTRUE;
}

static bool delivery(const uint8_t *peer)
{
    result_t a, b;
    if (!receive(&a) || !receive(&b) || a.kind != SENT || b.kind != DETAIL ||
        memcmp(a.addr, peer, 6) || memcmp(b.report.peer, peer, 6)) {
        return false;
    }
    const cedarmac_now_report_t *r = &b.report;
    if (a.status != (r->status == CEDARMAC_NOW_ACKED ? ESP_NOW_SEND_SUCCESS : ESP_NOW_SEND_FAIL)) {
        return false;
    }
    // Report what happened even when the first attempt missed its ACK.
    // The runner checks each outcome and the firmware checks totals.
    printf("PAIR DELIVERY %u %u %u %lld\n", r->status, r->attempts, r->retries,
           (long long)r->elapsed_us);
    return true;
}

static bool check_schedule(const uint8_t *peer)
{
    // This station's unused SoftAP address is the offline destination.
    // The second send expires before the first can exhaust its retries.
    static const uint8_t payload = 74;
    const cedarmac_now_policy_t retry = {.max_retries = 6};
    const cedarmac_now_policy_t update = {.max_age_us = 30000, .max_retries = 1};
    if (cedarmac_now_send(offline, &payload, 1, &retry) != ESP_OK ||
        cedarmac_now_send(peer, &payload, 1, &update) != ESP_OK) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    if (!delivery(peer) || !delivery(offline)) {
        return false;
    }
#else
    if (!delivery(offline) || !delivery(peer)) {
        return false;
    }
#endif
    cedarmac_now_stats_t s;
    return !uxQueueMessagesWaiting(results) &&
           cedarmac_now_get_peer_stats(offline, &s) == ESP_OK &&
           !s.depth && !s.in_flight && s.attempts == 7 && s.retries == 6 &&
           s.failed == 1 && s.callbacks == 1;
}

static bool check_policy(const uint8_t *peer, bool reachable)
{
    static const uint8_t payload = 73;
    cedarmac_now_stats_t start, end;
    const cedarmac_now_policy_t once = {0}, retry = {.max_retries = 6}, fresh = {.max_age_us = 100};
    if (cedarmac_now_get_peer_stats(peer, &start) != ESP_OK ||
        (reachable && (start.accepted || start.callbacks || start.attempts || start.peak)) ||
        cedarmac_now_set_peer_policy(peer, &once) != ESP_OK ||
        esp_now_send(peer, &payload, 1) != ESP_OK || !delivery(peer)) {
        return false;
    }
    if (!reachable) {
        // Hold the queue through all retries. The next packet must
        // expire in the queue, before its first attempt reaches DMA.
        if (cedarmac_now_send(peer, &payload, 1, &retry) != ESP_OK ||
            cedarmac_now_send(peer, &payload, 1, &fresh) != ESP_OK ||
            !delivery(peer) || !delivery(peer)) {
            return false;
        }
    }
    if (cedarmac_now_get_peer_stats(peer, &end) != ESP_OK || end.depth || end.in_flight ||
        uxQueueMessagesWaiting(results) || cedarmac_now_set_peer_policy(peer, NULL) != ESP_OK) {
        return false;
    }
    unsigned sends = reachable ? 1 : 3;
    return end.accepted - start.accepted == sends && end.callbacks - start.callbacks == sends &&
           end.acked - start.acked == (unsigned)reachable &&
           end.failed - start.failed == (reachable ? 0u : 2u) &&
           end.expired - start.expired == (unsigned)!reachable &&
           end.attempts - start.attempts == (reachable ? 1u : 8u) &&
           end.retries - start.retries == (reachable ? 0u : 6u) && (reachable || end.peak >= 2);
}

esp_err_t now_test_check(char op, const uint8_t *peer, esp_now_send_cb_t restore)
{
    if (!results) {
        results = xQueueCreate(8, sizeof(result_t));
        if (!results) {
            return ESP_ERR_NO_MEM;
        }
    }
    if (op == 'P' && !peer) {
        esp_now_peer_info_t inactive = {.ifidx = WIFI_IF_STA};
        ESP_RETURN_ON_ERROR(esp_read_mac(offline, ESP_MAC_WIFI_SOFTAP), "test", "SoftAP address");
        memcpy(inactive.peer_addr, offline, 6);
        ESP_RETURN_ON_ERROR(esp_now_add_peer(&inactive), "test", "offline peer");
        for (unsigned i = 1; i < 32; ++i) {
            esp_now_peer_info_t p = {.peer_addr = {2, 0, 0, 0, 1, i}, .ifidx = WIFI_IF_STA};
            esp_err_t err = esp_now_add_peer(&p);
            if (err != ESP_OK) {
                return err;
            }
        }
        return ESP_OK;
    }
    if (!peer) {
        return ESP_ERR_INVALID_STATE;
    }
    if (op == 'G') {
        return cedarmac_now_set_responder(peer, true);
    }
    if (op == 'A' || op == 'F' || op == 'I') {
        esp_now_peer_num_t n;
        if (esp_now_get_peer_num(&n) != ESP_OK || n.total_num != 33 || n.encrypt_num != 1 ||
            esp_now_register_send_cb(sent) != ESP_OK) {
            return ESP_ERR_INVALID_STATE;
        }
        bool ok = cedarmac_now_set_report_cb(report) == ESP_OK &&
                  (op == 'I' ? check_schedule(peer) : check_policy(peer, op == 'A'));
        esp_err_t reset = cedarmac_now_set_report_cb(NULL);
        return esp_now_register_send_cb(restore) == ESP_OK && reset == ESP_OK && ok ?
               ESP_OK : ESP_ERR_INVALID_RESPONSE;
    }
    if (op != 'S' && op != 'H' && op != 'C') {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t channels[] = {1, 6, 11};
    esp_err_t err = cedarmac_now_recover(peer, channels, op == 'H' ? 0 : sizeof(channels), 160, found);
    if (err == ESP_OK && op == 'C') {
        err = cedarmac_now_cancel_recovery();
    }
    if (err != ESP_OK) {
        return err;
    }
    result_t r;
    if (!receive(&r) || r.kind != SEARCH) {
        return ESP_ERR_TIMEOUT;
    }
    printf("PAIR SEARCH %u %u\n", r.status, r.channel);
    return ESP_OK;
}
