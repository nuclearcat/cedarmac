// SPDX-License-Identifier: MIT
#include "now_radio.h"
#include "esp32_radio.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

wmac_t test_mac;
static int64_t time_us;
static int64_t window_edge;
static unsigned launches, finishes, callbacks;
static bool valid, queued, acked, group;
static uint8_t *wire;
static tx_sequences_t seq;

int64_t esp_timer_get_time(void) { return time_us; }
now_plan_t now_schedule(int64_t now)
{
    assert(now == time_us);
    return (now_plan_t){.edge = window_edge, .until = INT64_MAX};
}
uint32_t esp_random(void) { return ++launches; }
bool esp32_radio_tx_complete(void) { ++finishes; return false; }
bool now_can_retry(void) { return valid; }
void now_keys(wmac_t *mac) { assert(mac == &test_mac); }

bool now_take(wmac_t *mac, uint8_t frame[NOW_MAX_WIRE], now_tx_t *tx)
{
    assert(mac == &test_mac);
    if (!queued) {
        return false;
    }
    queued = false;
    wire = frame;
    const uint8_t src[] = {2, 0, 0, 0, 0, 1}, dst[] = {2, 0, 0, 0, 0, 2};
    size_t len = now_encode(frame, NOW_MAX_WIRE, src, group ? now_broadcast : dst,
                            now_oui, 23, src, sizeof(src));
    assert(len);
    *tx = (now_tx_t){.len = len + 4, .key_slot = WMAC_NOW_CLEAR};
    return true;
}

void now_complete(const now_tx_t *tx, bool result)
{
    assert(tx);
    assert(!callbacks++ && now_radio_idle());
    assert(launches == finishes);
    for (unsigned i = 0; i < NOW_MAX_WIRE; i++) {
        assert(!wire[i]);
    }
    acked = result;
}

static void start(bool broadcast)
{
    assert(now_radio_idle());
    seq.legacy = 9;
    launches = finishes = callbacks = 0;
    group = broadcast;
    valid = queued = true;
    now_radio_service(&seq, NULL);
    assert(!now_radio_idle() && launches == 1 && seq.legacy == 10);
}

static void done(bool ack)
{
    assert(!now_radio_idle() && launches == finishes + 1);
    assert(wire[22] == 9 * 16 && !!(wire[1] & 8) == !!finishes);
    WMAC_REG(&test_mac, 0xcc8) = 1u << 3;
    WMAC_REG(&test_mac, 0x1258 - 60 * 3 + 24) = ack ? 0 : 0x5000;
    now_radio_service(&seq, NULL);
    WMAC_REG(&test_mac, 0xcc8) = 0;
    assert(seq.legacy == 10);
}

static void defer(void)
{
    start(false);
    for (unsigned i = 0; i < 4; ++i) {
        done(false);
    }
    assert(!now_radio_idle() && launches == 4 && !callbacks);
}

static void advance(unsigned us)
{
    int64_t retry = time_us + us;
    now_plan_t plan = now_radio_plan();
    assert(plan.edge == retry && !plan.until);
    window_edge = retry + 1000;
    assert(now_radio_plan().edge == retry);
    window_edge = retry - 1000;
    assert(now_radio_plan().edge == window_edge);
    window_edge = 0;
    unsigned before = launches;
    time_us += us - 1;
    now_radio_service(&seq, NULL);
    assert(launches == before && !callbacks && !now_radio_idle());
    assert(now_radio_plan().edge == retry);
    time_us++;
    now_radio_service(&seq, NULL);
    assert(launches == before + 1 && !callbacks && !now_radio_idle());
    assert(!now_radio_plan().edge);
}

int main(void)
{
    defer();
    advance(5000);
    done(true);
    assert(acked && callbacks == 1 && launches == 5);
    defer();
    valid = false;
    now_radio_service(&seq, NULL);
    assert(!acked && callbacks == 1 && launches == 4);
    assert(!now_radio_plan().edge && now_radio_plan().until == INT64_MAX);
    defer();
    for (unsigned delay = 5000; delay <= 20000; delay *= 2) {
        advance(delay);
        done(false);
    }
    assert(!acked && callbacks == 1 && launches == 7);
    puts("PASS ESP-NOW retries arm 5/10/20 ms alarms and preserve earlier window boundaries");
    start(true);
    done(false);
    assert(!acked && callbacks == 1 && launches == 1);
    puts("PASS ESP-NOW spaced unicast retries, channel changes, exhaustion and broadcast");
}
