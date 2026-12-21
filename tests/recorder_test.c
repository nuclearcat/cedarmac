// SPDX-License-Identifier: MIT
#include "idf_driver.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

idf_runtime_t idf;
static idf_stats_t counters;
static int64_t now = INT64_C(1) << 34;
static unsigned samples;

int64_t idf_clock_us(void) { return now; }

void idf_radio_stats(idf_stats_t *s)
{
    assert(idf.started && s->ps_policy == (unsigned)idf.ps);
    *s = counters;
    ++samples;
}

int main(void)
{
    cedarmac_sta_record_t entries[CONFIG_CEDARMAC_STA_RECORDS];
    cedarmac_sta_history_t status;
    idf_recorder_clear();
    assert(idf_recorder_read(NULL, 0, &status) == ESP_OK && !status.available);
    assert(idf_recorder_read(NULL, 1, &status) == ESP_ERR_INVALID_ARG);
    assert(idf_recorder_read(entries, 1, NULL) == ESP_ERR_INVALID_ARG);
    assert(idf_recorder_arm(CEDARMAC_RECORD_QUEUE_DROP) == ESP_OK);
    idf_recorder_poll();
    assert(!samples);
    idf.started = idf.connecting = true;
    counters = (idf_stats_t){.channel = 1, .sta_tx = 99, .sta_drops = 4, .rx_skipped = 42};
    idf_recorder_event(CEDARMAC_RECORD_JOIN, 0);
    counters.channel = 6;
    counters.rx_skipped = 0; // The previous receive agreement was released.
    idf.connected = true;
    idf.connecting = false;
    ++now;
    idf_recorder_event(CEDARMAC_RECORD_CONNECTED, 0);
    now += 99999;
    idf_recorder_poll();
    assert(samples == 2);
    ++now;
    idf_recorder_poll();
    assert(samples == 3);
    assert(idf_recorder_read(entries, 8, &status) == ESP_OK && status.copied == 2);
    assert(entries[0].events == CEDARMAC_RECORD_JOIN && !entries[0].tx);
    assert(entries[1].events == (CEDARMAC_RECORD_CONNECTED | CEDARMAC_RECORD_CHANNEL));
    assert(entries[1].time_us == now - 100000 && entries[1].join == 1);
    puts("PASS  Station recorder separates joins and samples only on active radio ticks");

    counters = (idf_stats_t){.channel = 6, .sta_tx = 107, .sta_retries = 15, .delivered = 6,
        .sta_failures = 4, .sta_timeouts = 1, .sta_collisions = 6, .sta_queue = 16, .sta_waits = 4,
        .sta_wait_peak_us = 70000, .sta_wait_timeouts = 2, .sta_drops = 6, .rx_nomem = 1,
        .sta_nomem = 3, .netif_nomem = 1, .netif_drops = 2, .rx_skipped = 1, .naps = 3,
        .missed = 2, .ps_effective = WIFI_PS_MAX_MODEM};
    now += 300000;
    idf_recorder_poll();
    assert(idf_recorder_read(entries, 1, &status) == ESP_OK && status.copied == 1);
    assert(status.frozen && status.available == 3 && !status.overwritten);
    cedarmac_sta_record_t r = entries[0];
    assert(r.events == (CEDARMAC_RECORD_ALL & ~(CEDARMAC_RECORD_JOIN | CEDARMAC_RECORD_CONNECTED |
                                               CEDARMAC_RECORD_DISCONNECTED | CEDARMAC_RECORD_CHANNEL)));
    assert(r.tx == 8 && r.queue_drops == 2 && r.wait_peak_us == 70000 && r.no_memory == 5);
    assert(r.queue == 16 && r.wait_timeouts == 2 && r.power_save == 2 && r.unconfirmed == 4);
    assert(idf_recorder_arm(UINT32_MAX) == ESP_ERR_INVALID_ARG);
    idf_recorder_event(CEDARMAC_RECORD_DISCONNECTED, 8);
    now += 100000;
    idf_recorder_poll();
    assert(samples == 4 && idf_recorder_read(entries, 1, &status) == ESP_OK);
    assert(!memcmp(entries, &r, sizeof(r)) && status.freeze_on == CEDARMAC_RECORD_QUEUE_DROP);
    puts("PASS  Station recorder freezes on the matching sample and retains counters across stop");

    assert(idf_recorder_arm(CEDARMAC_RECORD_DISCONNECTED) == ESP_OK);
    assert(idf_recorder_read(NULL, 0, &status) == ESP_OK && !status.frozen && !status.available);
    for (unsigned i = 0; i < CONFIG_CEDARMAC_STA_RECORDS + 4; ++i) {
        now += 100000;
        ++counters.sta_retries;
        idf_recorder_poll();
    }
    idf_recorder_event(CEDARMAC_RECORD_DISCONNECTED, 8);
    idf.connected = idf.started = false;
    assert(idf_recorder_read(entries, CONFIG_CEDARMAC_STA_RECORDS, &status) == ESP_OK);
    assert(status.copied == CONFIG_CEDARMAC_STA_RECORDS && status.overwritten == 5 && status.frozen);
    for (unsigned i = 0; i + 1 < status.copied; ++i) {
        assert(entries[i].events == CEDARMAC_RECORD_RETRY && entries[i].retries == 1);
        assert(entries[i].time_us <= entries[i + 1].time_us);
    }
    assert(idf_recorder_read(entries, 2, &status) == ESP_OK && status.copied == 2);
    assert(entries[0].retries == 1 && entries[1].events == CEDARMAC_RECORD_DISCONNECTED);
    assert(entries[1].reason == 8 && entries[1].join == 1);
    assert(idf_recorder_read(NULL, 0, &status) == ESP_OK && status.frozen && !status.copied);
    idf_recorder_clear();
    assert(idf_recorder_read(NULL, 0, &status) == ESP_OK && !status.available && !status.frozen);
    puts("PASS  Station recorder rearms, wraps, reads the newest entries in order and clears on reset");
}
