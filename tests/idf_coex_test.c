// SPDX-License-Identifier: MIT
// Check the Wi-Fi side of ESP-IDF's shared scheduler. Bluetooth can be
// absent, so losing a request must not prevent a later station start.
#include "idf_driver.h"
#include "idf_coex.h"
#include "private/esp_coexist_internal.h"
#include <assert.h>
#include <stdio.h>

static bool initialized, enabled, fail_init, fail_enable, bt;
static unsigned requests[42], flags, scheme_ms, primary, secondary, restarts;

esp_err_t coex_init(void)
{
    assert(!initialized);
    initialized = !fail_init;
    return initialized ? ESP_OK : ESP_ERR_NO_MEM;
}

void coex_deinit(void)
{
    assert(initialized && !enabled);
    initialized = false;
}

esp_err_t coex_enable(void)
{
    assert(initialized && !enabled);
    enabled = !fail_enable;
    return enabled ? ESP_OK : ESP_FAIL;
}

void coex_disable(void)
{
    assert(enabled && !flags);
    for (unsigned i = 0; i < 42; ++i) {
        assert(!requests[i]);
    }
    enabled = false;
}

uint32_t coex_status_get(uint8_t bitmap)
{
    assert(enabled && bitmap == COEX_STATUS_GET_BT_BITMAP);
    return bt;
}

int coex_wifi_request(uint32_t event, uint32_t latency, uint32_t duration)
{
    assert(enabled && event < 42 && !latency && duration && duration <= 1000000);
    if (!bt) {
        return ESP_ERR_INVALID_STATE;
    }
    requests[event] = duration;
    return 0;
}

int coex_wifi_release(uint32_t event)
{
    assert(enabled && event < 42);
    requests[event] = 0;
    return 0;
}

int coex_wifi_channel_set(uint8_t channel, uint8_t second)
{
    assert(enabled);
    primary = channel;
    secondary = second;
    return 0;
}

void coex_schm_status_bit_clear(uint32_t type, uint32_t bits)
{
    assert(enabled && type == COEX_SCHM_ST_TYPE_WIFI);
    flags &= ~bits;
}

void coex_schm_status_bit_set(uint32_t type, uint32_t bits)
{
    assert(enabled && type == COEX_SCHM_ST_TYPE_WIFI);
    flags |= bits;
}

int coex_schm_interval_set(uint32_t ms)
{
    assert(enabled && ms && ms <= 5000);
    scheme_ms = ms;
    return 0;
}

int coex_schm_process_restart(void)
{
    assert(enabled);
    ++restarts;
    return 0;
}

#define call(opcode, ...) idf_dispatch(&(idf_command_t){.op = (opcode), __VA_ARGS__})

void idf_coex_test(void)
{
    assert(!initialized);
    fail_init = true;
    assert(call(IDF_INIT) == ESP_ERR_NO_MEM);
    fail_init = false;
    assert(call(IDF_INIT) == ESP_OK && call(IDF_RESTORE) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    fail_enable = true;
    assert(call(IDF_START) == ESP_FAIL && !idf.started);
    fail_enable = false;
    assert(call(IDF_START) == ESP_OK && enabled && !flags);
    bt = true;
    idf_coex_tx();
    assert(!requests[9]);
    idf_coex_scan(1);
    assert(flags == 1 && primary == 1 && !secondary && requests[0] == 25000);
    idf_coex_tx();
    assert(requests[9] == 20000 && !idf_coex_wait(900000, 0));
    idf_coex_join(6);
    assert(flags == 2 && primary == 6);
    unsigned before = restarts;
    idf_coex_connected(6, WIFI_SECOND_CHAN_BELOW, 100, 10, 1000000);
    assert(flags == 4 && scheme_ms == 1024 && primary == 6 && secondary == WIFI_SECOND_CHAN_BELOW);
    assert(requests[1] == 102400 && restarts == before + 1);
    // A Classic link may be opened after Wi-Fi. A pending ESP-NOW
    // receive window always wins when it starts sooner.
    bt = false;
    assert(!idf_coex_wait(1005000, 0));
    bt = true;
    assert(idf_coex_wait(1010000, 1015000) == 1015000);
    assert(idf_coex_wait(1010000, 0) == 1025000);
    int64_t searching = idf_coex_wait(1025000, 0);
    assert(searching > 1025000 && searching < 1025000 + 102400);
    idf_coex_wake();
    assert(requests[0] == 25000);
    idf_coex_beacon(1060000);
    assert(!requests[0] && requests[1] == 50000 && restarts == before + 2);
    int64_t next = 1060000 + 102400 - 6000;
    assert(idf_coex_wait(1060000, next + 1) == next);
    assert(idf_coex_wait(next + 3000, 0) == next + 102400 && requests[0] == 22000);
    // A long modem nap must not accumulate drift or trigger expired
    // requests. Even a missed beacon leaves the next one scheduled.
    coex_wifi_release(0);
    assert(idf_coex_wait(next + 9 * 102400 + 30000, 0) == next + 10 * 102400);
    assert(!requests[0]);
    assert(idf_coex_wait(next + 10 * 102400, 0) == next + 11 * 102400 && requests[0] == 25000);
    idf_coex_tx();
    assert(requests[9] == 12000);
    idf_coex_scan(11);
    assert(!idf_coex_wait(3000000, 0));
    idf_coex_connected(11, 0, 1, 1, 3000000);
    assert(idf_coex_wait(4000000, 4010000) == 4010000);
    idf_coex_connected(11, 0, UINT16_MAX, UINT16_MAX, 5000000);
    assert(scheme_ms == 5000 && requests[1] <= 150000);
    assert(call(IDF_STOP) == ESP_OK && !enabled);
    assert(!idf_coex_wait(6000000, 0));
    assert(call(IDF_START) == ESP_OK && enabled && !requests[41]);
    assert(call(IDF_STOP) == ESP_OK && call(IDF_DEINIT) == ESP_OK && !initialized);
    puts("PASS  Classic scheduler lifecycle, association, beacon windows and TX requests");
}
