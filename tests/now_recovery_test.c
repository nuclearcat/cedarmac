// SPDX-License-Identifier: MIT
// Real ESP-NOW peer table, protected RX checks, send queue and visit worker.
#include "now.h"
#include "esp32_radio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t local[6] = {2, 0, 0, 0, 0, 1}, hub[6] = {2, 0, 0, 0, 0, 2};
static const uint8_t other[6] = {2, 0, 0, 0, 0, 3}, plain[6] = {2, 0, 0, 0, 0, 4};
static const uint8_t data[] = {55};
static uint8_t frame[NOW_MAX_WIRE], home = 6, channel = 6, fail_tune;
static wmac_t mac;
static int64_t clock_us = INT64_C(1) << 34;
static unsigned pn, callbacks, sends, events;
static cedarmac_now_search_status_t status;
static uint8_t reported;
enum { SIZE = 27, TYPE = 9, CHANNEL = 10 };

static void wake(void) {}
int64_t esp_timer_get_time(void) { return clock_us; }
esp_err_t esp32_radio_tune(uint8_t next, uint8_t secondary)
{
    assert(!secondary && next && next <= 11);
    return next == fail_tune ? ESP_FAIL : ESP_OK;
}

void now_report_visit(const now_visit_t *v, bool ok)
{
    assert(!v->recovering && ok);
    ++events;
}

static void done(cedarmac_now_search_status_t result, uint8_t ch)
{
    assert(esp_now_is_peer_exist(hub)); // Callback runs outside the lock.
    assert(!ch || ch == home);
    status = result;
    reported = ch;
    ++callbacks;
}

static void send_done(const esp_now_send_info_t *info, esp_now_send_status_t result)
{
    assert(!memcmp(info->des_addr, hub, 6) && result == ESP_NOW_SEND_SUCCESS);
    ++sends;
}

#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
static unsigned reports;
static void report(const cedarmac_now_report_t *result)
{
    assert(result->status == CEDARMAC_NOW_ACKED);
    ++reports;
}
#endif

static void add(const uint8_t *addr, bool secure)
{
    esp_now_peer_info_t p = {.ifidx = WIFI_IF_STA, .encrypt = secure};
    memcpy(p.peer_addr, addr, 6);
    memset(p.lmk, addr[5], sizeof(p.lmk));
    assert(esp_now_add_peer(&p) == ESP_OK);
}

static void step(unsigned elapsed_ms)
{
    clock_us += elapsed_ms * 1000;
    assert(now_service_visit(&channel, &home) > 0);
    now_keys(&mac);
}

// As in the ordinary receive tests, model a verified hardware completion
// with its IV retained and its eight-byte integrity trailer removed.
static bool receive(const uint8_t *from, const uint8_t *bytes, bool verified)
{
    uint8_t buf[NOW_MAX_WIRE];
    size_t len = now_encode(buf, NOW_FRAME, from, local, now_oui, 1, bytes, SIZE);
    assert(len);
    memmove(buf + 32, buf + 24, len - 24);
    memset(buf + 24, 0, 8);
    buf[1] = 0x40;
    buf[24] = ++pn;
    buf[27] = 0xe0;
    wifi_pkt_rx_ctrl_t info = {.channel = channel};
    return now_receive(&mac, buf, len + 8, verified ? 8 : 0, &info);
}

static now_tx_t take(uint8_t *bytes)
{
    now_tx_t tx;
    assert(now_take(&mac, frame, &tx) && tx.len && tx.key_slot < WMAC_NOW_KEYS);
    assert(!memcmp(frame + 4, hub, 6));
    if (bytes) {
        now_message_t msg;
        assert(now_decode(frame + NOW_HEADER + 8, tx.len - NOW_HEADER - 20, now_oui, &msg));
        assert(msg.len == SIZE && !memcmp(msg.data, "CedarNOW", 8) && msg.data[8] == 1);
        memcpy(bytes, msg.data, SIZE);
        assert(bytes[CHANNEL] == channel);
    }
    return tx;
}

static void gateway(void)
{
    uint8_t q[SIZE] = {'C','e','d','a','r','N','O','W',1,1,6,43}, reply[SIZE];
    assert(!receive(hub, q, true));
    assert(cedarmac_now_set_responder(plain, true) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_set_responder(hub, true) == ESP_OK);
    assert(!receive(hub, q, false));
    // No callback is registered. A clear broadcast must not reach one.
    uint8_t clear[NOW_MAX_WIRE];
    size_t n = now_encode(clear, NOW_FRAME, hub, now_broadcast, now_oui, 1, q, SIZE);
    wifi_pkt_rx_ctrl_t info = {.channel = channel};
    assert(n && !now_receive(&mac, clear, n, 0, &info));
    assert(receive(hub, q, true));
    now_tx_t tx = take(reply);
    q[TYPE] = 2;
    assert(!memcmp(q, reply, SIZE));
    now_complete(&tx, true);
    assert(!sends);
    now_home(0, false, false);
    now_home(11, true, false);
    now_keys(&mac);
    channel = 11;
    q[TYPE] = 1;
    assert(receive(hub, q, true) && !now_take(&mac, frame, &tx));
    q[CHANNEL] = 11;
    assert(receive(hub, q, true));
    tx = take(reply);
    assert(reply[TYPE] == 2 && reply[11] == 43);
    now_complete(&tx, true);
    esp_now_peer_info_t p;
    assert(esp_now_get_peer(hub, &p) == ESP_OK && esp_now_mod_peer(&p) == ESP_OK);
    now_keys(&mac);
    assert(!receive(hub, q, true)); // Re-registration revoked permission.
    channel = home;
    now_home(home, true, false);
    now_keys(&mac);
    puts("PASS  ESP-NOW recovery requires paired opt-in and follows the gateway Wi-Fi channel");
}

static void sensor(void)
{
    uint8_t list[] = {6, 1, 1, 11}, probe[SIZE], stale[SIZE];
    assert(cedarmac_now_recover(plain, NULL, 0, 20, done) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_recover(hub, NULL, 1, 20, done) == ESP_ERR_INVALID_ARG);
    assert(cedarmac_now_recover(hub, (uint8_t[]){12}, 1, 20, done) == ESP_ERR_INVALID_ARG);
    assert(cedarmac_now_recover(hub, list, 4, 19, done) == ESP_ERR_INVALID_ARG);
    assert(cedarmac_now_recover(hub, list, 4, 20, done) == ESP_OK);
    memset(list, 0, sizeof(list));
    assert(esp_now_deinit() == ESP_ERR_INVALID_STATE);
    assert(esp_now_set_wake_window(0) == ESP_OK);
    step(0);
    assert(!now_schedule(clock_us).until && channel == 6);
    now_tx_t tx = take(stale);
    assert(stale[TYPE] == 1);
    now_complete(&tx, true); // A MAC ACK alone must not stop the search.
    assert(esp_now_del_peer(hub) == ESP_ERR_INVALID_STATE);
    assert(esp_now_send(hub, data, 1) == ESP_ERR_INVALID_STATE);
    assert(esp_now_set_pmk((uint8_t[16]){4}) == ESP_ERR_INVALID_STATE);
    assert(esp_now_set_user_oui(NULL) == ESP_ERR_INVALID_STATE);
    step(20);
    step(1);
    assert(channel == 1 && home == 6);
    tx = take(probe);
    now_complete(&tx, false);
    stale[TYPE] = 2;
    stale[CHANNEL] = 1;
    assert(receive(hub, stale, true)); // Old challenge, valid peer.
    probe[TYPE] = 2;
    assert(!receive(other, probe, true));
    assert(!receive(hub, probe, false));
    clock_us += 20000;
    assert(receive(hub, probe, true)); // At the deadline is too late.
    step(0);
    step(1);
    assert(!callbacks && channel == 11 && home == 6);
    tx = take(probe);
    probe[TYPE] = 2;
    assert(receive(hub, probe, true));
    step(20);
    assert(!callbacks && !now_can_retry()); // Wait for in-flight DMA.
    now_complete(&tx, false);
    step(1);
    assert(callbacks == 1 && status == CEDARMAC_NOW_FOUND && reported == 11);
    assert(!events && !sends && home == 11 && now_schedule(clock_us).until);
    assert(esp_now_send(hub, data, 1) == ESP_OK);
    assert(cedarmac_now_recover(hub, NULL, 0, 20, done) == ESP_ERR_INVALID_STATE);
    tx = take(NULL);
    now_complete(&tx, true);
    assert(sends == 1);
    puts("PASS  ESP-NOW bounded home-first search, fresh encrypted reply, sleep and DMA ownership");
}

static void restore(void)
{
    uint8_t probe[SIZE], next = 1;
    for (unsigned i = 0; i < 4; ++i) {
        assert(cedarmac_now_recover(hub, &next, 1, 20, done) == ESP_OK);
        step(0);
        assert(channel == 11);
        now_tx_t tx = take(probe);
        now_complete(&tx, false);
        step(20);
        if (i == 2) {
            fail_tune = next;
        }
        step(1);
        if (i != 2) {
            assert(channel == 1);
            if (i == 1) {
                tx = take(probe);
                now_complete(&tx, true);
                probe[TYPE] = 2;
                assert(receive(hub, probe, true));
                assert(cedarmac_now_cancel_recovery() == ESP_OK);
            }
            if (i == 3) {
                fail_tune = home;
            }
            step(20);
            if (i == 3) {
                step(1);
                step(1);
                assert(!reported && channel == 1);
                assert(esp_now_send(hub, data, 1) != ESP_OK);
                fail_tune = 0;
                step(1);
            }
        }
        fail_tune = 0;
        assert(callbacks == 2 + i && home == 11 && channel == 11);
        assert(status == (i == 0 ? CEDARMAC_NOW_NOT_FOUND :
                          i == 1 ? CEDARMAC_NOW_CANCELLED_SEARCH : CEDARMAC_NOW_SEARCH_ERROR));
    }
    assert(cedarmac_now_cancel_recovery() == ESP_ERR_INVALID_STATE);
    assert(cedarmac_now_recover(hub, NULL, 0, 20, done) == ESP_OK);
    step(0);
    now_tx_t tx = take(probe);
    assert(cedarmac_now_cancel_recovery() == ESP_OK);
    step(1);
    assert(!now_can_retry() && callbacks == 5);
    now_complete(&tx, false);
    step(1);
    assert(callbacks == 6 && status == CEDARMAC_NOW_CANCELLED_SEARCH && channel == 11);
    assert(cedarmac_now_recover(hub, NULL, 0, 20, done) == ESP_OK);
    step(0);
    tx = take(probe);
    now_complete(&tx, true);
    probe[TYPE] = 2;
    assert(receive(hub, probe, true));
    step(20);
    assert(callbacks == 7 && status == CEDARMAC_NOW_FOUND && reported == 11);
    assert(!events && sends == 1);
    esp_now_remain_on_channel_t r = {.type = WIFI_ROC_REQ, .channel = 3, .wait_time_ms = 25};
    assert(esp_now_remain_on_channel(&r) == ESP_OK);
    step(0);
    assert(channel == 3);
    step(25);
    assert(events == 1 && channel == home && home == 11);
    puts("PASS  ESP-NOW recovery cancellation, failed tune, lost home, retry and ordinary visits");
}

int main(void)
{
    now_attach(local, NULL, wake);
    now_home(home, true, false);
    assert(esp_now_init() == ESP_OK && esp_now_register_send_cb(send_done) == ESP_OK);
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    assert(cedarmac_now_set_report_cb(report) == ESP_OK);
#endif
    assert(esp_now_set_pmk((uint8_t[16]){1}) == ESP_OK);
    add(hub, true);
    add(other, true);
    add(plain, false);
    now_keys(&mac);
    gateway();
    sensor();
    restore();
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    cedarmac_now_stats_t stats;
    assert(cedarmac_now_get_peer_stats(hub, &stats) == ESP_OK);
    assert(stats.accepted == 1 && stats.acked == 1 && stats.callbacks == 1);
    assert(!stats.depth && !stats.in_flight && !stats.cancelled && !stats.failed);
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_TX_POLICY
    assert(reports == 1);
#endif
    assert(esp_now_deinit() == ESP_OK && now_detach());
    return 0;
}
