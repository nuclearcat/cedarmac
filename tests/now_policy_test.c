// SPDX-License-Identifier: MIT
// Exercise the public send APIs, real queue and DMA completion loop together.
#include "cedarmac.h"
#include "now_radio.h"
#include "esp32_radio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

wmac_t test_mac;
static int64_t clock_us = (INT64_C(1) << 33);
static unsigned launches, finishes, reports, callbacks, failures;
static cedarmac_now_report_t last;
static const uint8_t local[6] = {2, 0, 0, 0, 0, 1}, a[6] = {2, 0, 0, 0, 0, 2};
static const uint8_t b[6] = {2, 0, 0, 0, 0, 3}, data[] = {42};

int64_t esp_timer_get_time(void) { return clock_us; }
uint32_t esp_random(void) { return ++launches; }
bool esp32_radio_tx_complete(void) { ++finishes; return false; }
static void wake(void) {}

static void report(const cedarmac_now_report_t *r)
{
    assert(esp_now_is_peer_exist(r->peer)); // Callback must run outside the mutex.
    assert(r->retries == (r->attempts ? r->attempts - 1 : 0));
    last = *r;
    ++reports;
}

static void sent(const esp_now_send_info_t *info, esp_now_send_status_t status)
{
    assert(esp_now_is_peer_exist(info->des_addr));
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    cedarmac_now_stats_t s;
    assert(cedarmac_now_get_peer_stats(info->des_addr, &s) == ESP_OK);
    assert(!s.in_flight && s.accepted == s.depth + s.callbacks);
    assert(s.callbacks == s.acked + s.broadcast_sent + s.failed + s.expired +
           s.cancelled + s.channel_changed + s.tx_errors);
#endif
    ++callbacks;
    failures += status == ESP_NOW_SEND_FAIL;
}

static void service(void)
{
    now_radio_service(NULL, NULL);
}

static void done(bool ack)
{
    assert(launches == finishes + 1 && !now_radio_idle());
    WMAC_REG(&test_mac, 0xcc8) = 1u << 3;
    WMAC_REG(&test_mac, 0x1258 - 60 * 3 + 24) = ack ? 0 : 0x5000;
    service();
    WMAC_REG(&test_mac, 0xcc8) = 0;
}

static esp_now_peer_info_t add(const uint8_t *address)
{
    esp_now_peer_info_t p = {.ifidx = WIFI_IF_STA};
    memcpy(p.peer_addr, address, 6);
    assert(esp_now_add_peer(&p) == ESP_OK);
    return p;
}

static void budgets(void)
{
    cedarmac_now_policy_t policy = {.max_retries = 7};
    assert(cedarmac_now_set_peer_policy(a, &policy) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_set_peer_policy(a, NULL) == ESP_ERR_ESPNOW_NOT_FOUND);
    assert(cedarmac_now_send(NULL, data, 1, NULL) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_send(now_broadcast, data, 1, NULL) == ESP_ERR_ESPNOW_ARG);
    esp_now_peer_info_t p = add(a);
    add(b);
    assert(cedarmac_now_send(a, data, 1, &policy) == ESP_ERR_ESPNOW_ARG);
    policy.max_retries = 0;
    assert(cedarmac_now_set_peer_policy(a, &policy) == ESP_OK);
    assert(esp_now_mod_peer(&p) == ESP_OK);
    assert(esp_now_send(a, data, 1) == ESP_OK);
    assert(cedarmac_now_set_peer_policy(a, NULL) == ESP_ERR_INVALID_STATE);
    assert(cedarmac_now_set_report_cb(NULL) == ESP_ERR_INVALID_STATE);
    assert(esp_now_deinit() == ESP_ERR_INVALID_STATE);
    service();
    done(false);
    assert(last.attempts == 1 && last.status == CEDARMAC_NOW_FAILED);
    assert(callbacks == 1 && reports == 1 && failures == 1 && now_radio_idle());

    policy.max_retries = 1;
    assert(cedarmac_now_send(a, data, 1, &policy) == ESP_OK);
    policy.max_retries = 0; // Queued request owns its copy.
    service();
    done(false);
    assert(reports == 1);
    clock_us += 17;
    done(true);
    assert(reports == 2 && last.attempts == 2 && last.elapsed_us == 17);
    assert(last.status == CEDARMAC_NOW_ACKED);
    assert(cedarmac_now_send(a, data, 1, NULL) == ESP_OK);
    service();
    done(false);
    assert(reports == 3 && last.attempts == 1 && failures == 2);
    puts("PASS  ESP-NOW zero retries, peer defaults, copied packet overrides and exact completions");
}

static void deadlines(void)
{
    cedarmac_now_policy_t policy = {.max_retries = 6, .max_age_us = 50};
    assert(esp_now_send(a, data, 1) == ESP_OK);
    assert(cedarmac_now_send(b, data, 1, &policy) == ESP_OK);
    service();
    clock_us += 50;
    done(true);
    assert(reports == 5 && callbacks == 5 && !memcmp(last.peer, b, 6));
    assert(last.status == CEDARMAC_NOW_EXPIRED && !last.attempts && last.elapsed_us == 50);
    assert(launches == finishes && now_radio_idle());

    assert(cedarmac_now_send(b, data, 1, &policy) == ESP_OK);
    service();
    clock_us += 60;
    done(true); // An ACK for an attempt already on the air still counts.
    assert(reports == 6 && last.status == CEDARMAC_NOW_ACKED && last.elapsed_us == 60);
    assert(cedarmac_now_send(b, data, 1, &policy) == ESP_OK);
    service();
    clock_us += 50;
    done(false);
    assert(reports == 7 && last.status == CEDARMAC_NOW_EXPIRED && last.attempts == 1);

    for (unsigned extra = 0; extra <= 1; ++extra) {
        policy.max_age_us = 5000 + extra;
        assert(cedarmac_now_send(b, data, 1, &policy) == ESP_OK);
        service();
        for (unsigned i = 0; i < 4; ++i) {
            done(false);
        }
        assert(now_radio_idle() == !extra);
        if (extra) {
            clock_us += 5001; // Late wake, already past the retry deadline.
            service();
        }
        assert(last.status == CEDARMAC_NOW_EXPIRED && last.attempts == 4);
        assert(now_radio_idle() && launches == finishes);
    }
    assert(reports == 9 && callbacks == reports && failures == 6);
    puts("PASS  ESP-NOW queue expiry, in-flight ACK, immediate retry and deferred retry deadlines");
}

static void fanout(void)
{
    add(now_broadcast);
    assert(esp_now_send(NULL, data, 1) == ESP_OK);
    service();
    done(false);
    assert(reports == 10 && last.attempts == 1 && !memcmp(last.peer, a, 6));
    for (unsigned n = 0; n < 4; ++n) {
        done(false);
    }
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    assert(now_retry_pending() && launches == finishes + 1);
    done(false); // The remaining broadcast can run before B retries.
    assert(reports == 10 && callbacks == 11 && !now_radio_idle());
#endif
    for (unsigned wait = 5000; wait <= 20000; wait *= 2) {
        clock_us += wait;
        service();
        done(false);
    }
    assert(reports == 11 && last.attempts == 7 && last.elapsed_us == 35000);
#ifndef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    done(false);
#endif
    assert(reports == 11 && callbacks == 12 && now_radio_idle());
    assert(cedarmac_now_set_peer_policy(a, NULL) == ESP_OK);
    assert(esp_now_send(a, data, 1) == ESP_OK);
    service();
    done(false);
    now_home(1, true, false);
    done(false);
    assert(reports == 12 && last.attempts == 2 && last.status == CEDARMAC_NOW_FAILED);
    now_visit_t visit;
    esp_now_remain_on_channel_t req = {.type = WIFI_ROC_REQ, .channel = 6, .wait_time_ms = 10};
    assert(esp_now_remain_on_channel(&req) == ESP_OK && now_visit_pending(&visit));
    now_visit_start();
    assert(esp_now_send(a, data, 1) == ESP_OK && now_visit_drain());
    assert(!now_visit_end(true));
    assert(reports == 13 && callbacks == 14 && last.status == CEDARMAC_NOW_CANCELLED);
    assert(!last.attempts && launches == finishes);
    puts("PASS  ESP-NOW fanout retains per-peer budgets, broadcast, retune and visit cancellation");
}

#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
static void diagnostics(void)
{
    cedarmac_now_stats_t s;
    assert(cedarmac_now_get_peer_stats(NULL, &s) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_get_peer_stats(a, NULL) == ESP_ERR_ESPNOW_ARG);
    assert(cedarmac_now_get_peer_stats(a, &s) == ESP_OK);
    assert(s.accepted == 7 && s.callbacks == 7 && s.acked == 2 && s.failed == 3);
    assert(s.channel_changed == 1 && s.cancelled == 1 && s.retries == 2 && s.attempts == 8);
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_OK);
    assert(s.accepted == 6 && s.expired == 4 && s.failed == 1 && s.acked == 1);
    assert(s.attempts == 17 && s.retries == 12);
    assert(cedarmac_now_get_peer_stats(now_broadcast, &s) == ESP_OK);
    assert(s.callbacks == 1 && !s.acked && !s.retries);
    for (int i = 0; i < 8; ++i) {
        assert(esp_now_send(b, data, 1) == ESP_OK);
    }
    assert(esp_now_send(NULL, data, 1) == ESP_ERR_ESPNOW_NO_MEM);
    assert(cedarmac_now_get_peer_stats(a, &s) == ESP_OK && !s.depth && s.queue_full == 1);
    service();
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_OK);
    assert(s.in_flight && s.depth == 8 && s.peak == 8 && s.queue_full == 1);
    for (int i = 0; i < 8; ++i) {
        done(true);
    }
    esp_now_peer_info_t p;
    assert(esp_now_get_peer(b, &p) == ESP_OK && esp_now_mod_peer(&p) == ESP_OK);
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_OK && s.callbacks == 14 && !s.depth);
    assert(esp_now_del_peer(b) == ESP_OK);
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_ERR_ESPNOW_NOT_FOUND);
    add(b);
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_OK && !s.accepted && !s.peak);
    assert(esp_now_send(now_broadcast, data, 1) == ESP_OK);
    service();
    done(true);
    assert(cedarmac_now_get_peer_stats(now_broadcast, &s) == ESP_OK);
    assert(s.broadcast_sent == 1 && !s.acked);
    puts("PASS  ESP-NOW peer accounting through admission, DMA, completion, callbacks and slot reuse");
}
#endif

#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
static void independent(void)
{
    const cedarmac_now_policy_t short_lived = {.max_age_us = 20000};
    unsigned start = reports;
    now_home(6, true, false);
    // A is silent, but an update for B expires in 20 ms. Model 250 us
    // attempts. A subsequent packet for A must stay behind the first one.
    assert(esp_now_send(a, data, 1) == ESP_OK);
    assert(cedarmac_now_send(a, data, 1, &short_lived) == ESP_OK);
    assert(cedarmac_now_send(b, data, 1, &short_lived) == ESP_OK);
    service();
    for (int i = 0; i < 4; ++i) {
        clock_us += 250;
        done(false);
    }
    assert(launches == finishes + 1 && now_retry_pending());
    assert(esp_now_del_peer(a) == ESP_ERR_INVALID_STATE);
    assert(esp_now_deinit() == ESP_ERR_INVALID_STATE);
    clock_us += 250;
    done(true);
    assert(reports == start + 1 && !memcmp(last.peer, b, 6));
    assert(last.status == CEDARMAC_NOW_ACKED && last.elapsed_us == 1250 && last.attempts == 1);
    assert(!now_radio_idle() && launches == finishes);
    now_plan_t plan = now_radio_plan();
    assert(plan.edge == clock_us + 4750 && !plan.until);
    clock_us = plan.edge - 1;
    service();
    assert(launches == finishes);
    ++clock_us;
    service();
    for (int i = 0; i < 3; ++i) {
        clock_us += 250;
        done(false);
        if (i < 2) {
            clock_us += 10000 << i;
            service();
        }
    }
    assert(reports == start + 3 && !memcmp(last.peer, a, 6));
    assert(last.status == CEDARMAC_NOW_EXPIRED && last.elapsed_us == 36750 && !last.attempts);
    assert(now_radio_idle() && launches == finishes);
    puts("PASS  A silent peer retains its retry budget while another peer finishes in 1250 us");

    // There was no other work at the fourth miss. A send arriving partway
    // through the wait still runs, and a channel change cancels the retry.
    assert(esp_now_send(a, data, 1) == ESP_OK);
    service();
    for (int i = 0; i < 4; ++i) {
        done(false);
    }
    clock_us += 300;
    assert(esp_now_send(b, data, 1) == ESP_OK);
    service();
    assert(now_retry_pending());
    done(true);
    assert(last.status == CEDARMAC_NOW_ACKED && !memcmp(last.peer, b, 6));
    now_home(1, true, false);
    service();
    assert(!memcmp(last.peer, a, 6) && last.status == CEDARMAC_NOW_FAILED && last.attempts == 4);
    assert(launches == finishes && now_radio_idle() && reports == start + 5);
    puts("PASS  A later peer uses a retry wait and a channel change prevents resubmission");
}

static void overlapping_waits(void)
{
    // Enter two overlapping waits, then complete a different destination
    // from a full ring. The first peer comes due during the broadcast.
    unsigned start = reports;
    for (unsigned i = 0; i < 7; ++i) {
        assert(esp_now_send(i % 2 ? b : a, data, 1) == ESP_OK);
    }
    assert(esp_now_send(now_broadcast, data, 1) == ESP_OK);
    service();
    for (unsigned i = 0; i < 8; ++i) {
        clock_us += 250;
        done(false);
    }
    assert(now_retry_pending() && reports == start && launches == finishes + 1);
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    cedarmac_now_stats_t s;
    assert(cedarmac_now_get_peer_stats(a, &s) == ESP_OK && s.in_flight && s.depth == 4);
    assert(cedarmac_now_get_peer_stats(b, &s) == ESP_OK && s.in_flight && s.depth == 3);
#endif
    assert(now_radio_plan().edge == clock_us + 4000);
    clock_us += 4000;
    assert(now_radio_plan().edge == clock_us + 1000);
    done(true);
    done(true);
    assert(last.attempts == 5 && !memcmp(last.peer, a, 6));
    // B is still waiting. A may send again, even across the ring wrap.
    assert(esp_now_send(b, data, 1) == ESP_OK);
    clock_us += 1000;
    done(true);
    assert(last.attempts == 1 && !memcmp(last.peer, a, 6));
    done(true);
    assert(last.attempts == 5 && !memcmp(last.peer, b, 6));
    for (unsigned i = 0; i < 5; ++i) {
        done(true);
        assert(last.attempts == 1 && !memcmp(last.peer, i % 2 ? a : b, 6));
    }
    assert(now_radio_idle() && reports == start + 8 && launches == finishes);
    puts("PASS  Overlapping retry timers preserve per-peer order across a full ring");
}

static void saved_frame(void)
{
    uint8_t frame[NOW_MAX_WIRE], copy[NOW_MAX_WIRE];
    now_tx_t tx;
    esp_now_peer_info_t p;
    assert(esp_now_get_peer(a, &p) == ESP_OK);
    p.encrypt = true;
    memset(p.lmk, 0x12, sizeof(p.lmk));
    assert(esp_now_set_pmk((uint8_t[16]){1}) == ESP_OK && esp_now_mod_peer(&p) == ESP_OK);
    assert(esp_now_send(a, data, 1) == ESP_OK && esp_now_send(b, data, 1) == ESP_OK);
    now_keys(&test_mac);
    assert(now_take(&test_mac, frame, &tx) && tx.len && (frame[1] & 0x40));
    tx.attempts = 4;
    frame[1] |= 8;
    frame[22] = 0x70;
    memcpy(copy, frame, tx.len);
    size_t len = tx.len;
    assert(now_defer(&tx, frame, clock_us + 5000));
    memset(frame, 0, sizeof(frame));
    assert(now_take(&test_mac, frame, &tx) && tx.len && !memcmp(frame + 4, b, 6));
    tx.attempts = 1;
    now_complete(&tx, true);
    assert(!now_take(&test_mac, frame, &tx));
    clock_us += 5000;
    assert(now_take(&test_mac, frame, &tx) && tx.attempts == 4 && tx.len == len);
    assert(!memcmp(frame, copy, len) && !now_retry_pending());
    ++tx.attempts;
    now_complete(&tx, true);
    assert(last.attempts == 5 && !memcmp(last.peer, a, 6));
    puts("PASS  A deferred encrypted submission resumes with identical bytes and retry state");
}

static void full_retry_list(void)
{
    // One fanout can have more waiting peers than the eight queue slots.
    // The ninth destination must keep ownership if it cannot be suspended.
    assert(esp_now_del_peer(now_broadcast) == ESP_OK);
    for (unsigned i = 0; i < 8; ++i) {
        add((uint8_t[6]){2, 0, 0, 0, 1, i});
    }
    unsigned start = reports;
    assert(esp_now_send(NULL, data, 1) == ESP_OK);
    now_keys(&test_mac);
    uint8_t frame[NOW_MAX_WIRE];
    now_tx_t tx;
    for (unsigned i = 0; i < 9; ++i) {
        assert(now_take(&test_mac, frame, &tx) && tx.len);
        tx.attempts = 4;
        assert(now_defer(&tx, frame, clock_us + 5000) == (i < 8));
    }
    assert(now_can_retry());
    clock_us += 5000;
    ++tx.attempts;
    now_complete(&tx, true);
    assert(last.peer[5] == 6 && last.peer[4] == 1);
    for (unsigned i = 0; i < 9; ++i) {
        assert(now_take(&test_mac, frame, &tx) && tx.len);
        assert(tx.attempts == (i == 8 ? 0 : 4));
        ++tx.attempts;
        now_complete(&tx, true);
    }
    assert(reports == start + 10 && !now_retry_pending() && now_radio_idle());
    puts("PASS  Fanout falls back to in-place retry at eight saved frames");
}
#endif

int main(void)
{
    wmac_configure(&test_mac);
    now_attach(local, NULL, wake);
    now_home(6, true, false);
    assert(esp_now_init() == ESP_OK);
    assert(cedarmac_now_set_report_cb(report) == ESP_OK);
    assert(esp_now_register_send_cb(sent) == ESP_OK);
    budgets();
    deadlines();
    fanout();
#ifdef CONFIG_CEDARMAC_ESPNOW_STATS
    diagnostics();
#endif
#ifdef CONFIG_CEDARMAC_ESPNOW_INDEPENDENT_RETRIES
    independent();
    overlapping_waits();
    saved_frame();
    full_retry_list();
#endif
    assert(cedarmac_now_set_report_cb(NULL) == ESP_OK);
    assert(esp_now_deinit() == ESP_OK && now_detach());
}
