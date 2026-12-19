// SPDX-License-Identifier: MIT
// Exercise the radio worker's actual sleep path with a deterministic
// timer, notification slot and MAC. No wall clock or radio required.
#include "radio_wait.h"
#include "radio_phy.h"
#include "freertos/task.h"
#include <assert.h>
#include <stdio.h>

wmac_t test_mac;
static mac_desc_t head = {.control = DMA_OWNED};
static radio_wait_t wait = {.timer = &head, .interrupt = &test_mac, .head = &head};
static int64_t clock_us, alarm_us;
static bool masked, paused, gated, light, busy, fail_timer, queued, early_tick, local;
static unsigned naps, sleeps, waits;

int64_t esp_timer_get_time(void) { return clock_us; }

esp_err_t esp_intr_disable(intr_handle_t h)
{
    assert(h == wait.interrupt && !masked && !paused && !gated);
    masked = true;
    return ESP_OK;
}

esp_err_t esp_intr_enable(intr_handle_t h)
{
    assert(h == wait.interrupt && masked && !paused && !gated);
    masked = false;
    return ESP_OK;
}

bool esp32_radio_pause(void)
{
    assert(masked && !paused);
    paused = true;
    return !busy;
}

void esp32_radio_resume(void)
{
    assert(masked && paused && !gated && !alarm_us);
    paused = false;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t h, uint64_t delay)
{
    assert(h == wait.timer && !alarm_us && delay && !gated);
    if (fail_timer) {
        return ESP_FAIL;
    }
    alarm_us = clock_us + delay;
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t h)
{
    assert(h == wait.timer && alarm_us && !gated);
    bool expired = clock_us >= alarm_us;
    alarm_us = 0;
    return expired ? ESP_ERR_INVALID_STATE : ESP_OK;
}

void radio_phy_sleep(void)
{
    assert(masked && paused && !gated && !light && alarm_us > clock_us);
    gated = true;
    ++naps;
}

void radio_phy_allow_light_sleep(bool allow)
{
    assert(gated && wait.light_sleep && light != allow);
    light = allow;
    sleeps += allow;
}

esp_err_t radio_phy_wake(void)
{
    assert(masked && paused && gated && !light);
    gated = false;
    return ESP_OK;
}

BaseType_t xTaskNotifyWait(uint32_t in, uint32_t out, uint32_t *cause, TickType_t ticks)
{
    assert(!in && out == UINT32_MAX && waits++ < 32);
    if (queued) {
        queued = false;
        *cause = 0; // eNoAction carries no bits but still interrupts a wait.
        return pdTRUE;
    }
    if (!ticks) {
        return 0;
    }
    assert(gated == masked && light == (gated && wait.light_sleep));
    if (early_tick || !alarm_us) {
        early_tick = false;
        clock_us += 1000;
        return 0;
    }
    clock_us = local ? clock_us + 500 : alarm_us;
    *cause = 0;
    return pdTRUE;
}

static int64_t nap(unsigned us)
{
    uint32_t cause = 0;
    int64_t elapsed = radio_wait_off(&wait, clock_us + us, &cause);
    assert(!gated && !paused && !masked && !light && !alarm_us);
    return elapsed;
}

int main(void)
{
    busy = true;
    assert(nap(80000) == -1);
    busy = false;
    assert(!nap(3999));
    head.control |= DMA_END;
    assert(!nap(80000));
    head.control = DMA_OWNED;
    WMAC_REG(&test_mac, WMAC_IRQ_STATUS) = WMAC_IRQ_MASK;
    assert(!nap(80000));
    WMAC_REG(&test_mac, WMAC_IRQ_STATUS) = 0;
    queued = true;
    assert(!nap(80000) && !queued);
    fail_timer = true;
    assert(!nap(80000) && !naps);
    fail_timer = false;
    puts("PASS  Busy MAC, partial RX, pending IRQ, local work and alarm failure prevent PHY sleep");

    clock_us = INT64_C(1) << 34;
    early_tick = true;
    assert(nap(75000) == 75000 && naps == 1 && !sleeps);
    wait.light_sleep = true;
    local = true;
    assert(nap(65535000) == 500 && naps == 2 && sleeps == 1);
    local = false;
    assert(nap(4000) == 4000 && naps == 3 && sleeps == 2);
    puts("PASS  Early tick, local TX during a long nap, wake guard and PHY restart order");

    uint32_t cause = 0;
    int64_t t = clock_us;
    radio_wait_on(wait.timer, t + 1250, 5, &cause);
    assert(clock_us == t + 1250 && !alarm_us && naps == 3);
    local = true;
    radio_wait_on(wait.timer, t + 9500, 1, &cause);
    assert(clock_us == t + 1750 && !alarm_us);
    radio_wait_on(wait.timer, t + 75000, 1, &cause);
    assert(clock_us == t + 2750 && !alarm_us);
    radio_wait_on(wait.timer, t, 1, &cause);
    assert(clock_us == t + 2750 && !alarm_us);
    puts("PASS  Awake RX timer preserves earlier task wakeups, protocol deadlines and sub-tick edges");
}
