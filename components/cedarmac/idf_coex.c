// SPDX-License-Identifier: MIT
#include "idf_coex.h"
#include "private/esp_coexist_internal.h"

#ifndef CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#error "Classic coexistence requires the ESP-IDF software scheduler"
#endif

// ESP32 ESP-IDF v6.1.1 scheduler ABI. The private header declares the
// functions but omits the Wi-Fi state bits and request IDs. Keep those
// values here. Request durations are in us, scheme intervals in ms.
enum { IDLE = 0, SCAN = 1, JOIN = 2, CONNECTED = 4 };
enum { BEACON = 0, WINDOW = 1, TX = 9, START = 41 };
enum { BEACON_US = 25000, LEAD_US = 6000, SEARCH_STEP_US = 8500 };
static uint32_t period_us, spacing_us;
static int64_t next_us;
static unsigned active;

static void state(unsigned bits, uint32_t ms)
{
    coex_schm_status_bit_clear(COEX_SCHM_ST_TYPE_WIFI, SCAN | JOIN | CONNECTED);
    coex_schm_status_bit_set(COEX_SCHM_ST_TYPE_WIFI, bits);
    coex_schm_interval_set(ms);
    active = bits;
    if (bits != CONNECTED) {
        next_us = 0;
    }
}

esp_err_t idf_coex_init(void)
{
    return coex_init();
}

void idf_coex_deinit(void)
{
    coex_deinit();
}

esp_err_t idf_coex_start(void)
{
    esp_err_t err = coex_enable();
    if (err == ESP_OK) {
        // A request may be declined while the other radio is off.
        coex_wifi_request(START, 0, 1000000);
    }
    return err;
}

void idf_coex_idle(void)
{
    coex_wifi_release(START);
    coex_wifi_release(TX);
    coex_wifi_release(BEACON);
    coex_wifi_release(WINDOW);
    period_us = 0;
    state(IDLE, 1000);
}

void idf_coex_stop(void)
{
    idf_coex_idle();
    coex_disable();
}

void idf_coex_scan(uint8_t channel)
{
    state(SCAN, 100);
    coex_wifi_channel_set(channel, 0);
    coex_schm_process_restart();
    coex_wifi_request(WINDOW, 0, 150000);
    coex_wifi_request(BEACON, 0, BEACON_US);
}

void idf_coex_join(uint8_t channel)
{
    state(JOIN, 100);
    coex_wifi_channel_set(channel, 0);
    coex_wifi_request(WINDOW, 0, 1000000);
}

void idf_coex_connected(uint8_t channel, uint8_t second, uint16_t interval_tu, uint16_t listen,
                        int64_t now)
{
    coex_wifi_channel_set(channel, second);
    period_us = (interval_tu ? interval_tu : 100u) * 1024u;
    uint64_t interval_ms = (uint64_t)period_us * (listen ? listen : 1) / 1000;
    state(CONNECTED, interval_ms > 5000 ? 5000 : interval_ms);
    coex_wifi_release(WINDOW);
    // Bootstrap reception even when Bluetooth was already active and
    // no associated beacon has synchronized the schedule yet.
    coex_schm_process_restart();
    coex_wifi_request(WINDOW, 0, period_us > 150000 ? 150000 : period_us);
    // A probe response may have led to the join. Until the first real
    // beacon, shift each receive window to cover a different phase.
    next_us = now + BEACON_US;
    spacing_us = period_us > SEARCH_STEP_US ? period_us - SEARCH_STEP_US : period_us;
}

void idf_coex_beacon(int64_t now)
{
    spacing_us = period_us;
    next_us = now + period_us - LEAD_US;
    coex_schm_process_restart();
    coex_wifi_request(WINDOW, 0, period_us > 100000 ? 50000 : period_us / 2);
    coex_wifi_release(BEACON);
}

int64_t idf_coex_wait(int64_t now, int64_t edge)
{
    // Avoid extra wakes without Classic or on APs with intervals too
    // short for a separate receive request and a Bluetooth time slice.
    if (!next_us || period_us < 2 * BEACON_US || !coex_status_get(COEX_STATUS_GET_BT_BITMAP)) {
        return edge;
    }
    if (now >= next_us) {
        // Skip expired slots after a nap. Keep the same phase across
        // missed beacons, without accumulating timer or worker latency.
        uint32_t late = (now - next_us) % spacing_us;
        next_us = now + spacing_us - late;
        if (late < 2 * LEAD_US) {
            coex_wifi_request(BEACON, 0, BEACON_US - late);
        }
    }
    return !edge || next_us < edge ? next_us : edge;
}

void idf_coex_wake(void)
{
    coex_wifi_request(BEACON, 0, BEACON_US);
}

void idf_coex_tx(void)
{
    if (active) {
        // Let this bounded grant expire. Releasing it at DMA completion
        // can preempt the peer's immediate response or Block ACK.
        coex_wifi_request(TX, 0, active == CONNECTED ? 12000 : 20000);
    }
}
