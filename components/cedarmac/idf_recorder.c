// SPDX-License-Identifier: MIT
// All writes and snapshot requests run on the same radio task. Sampling
// neither wakes the radio nor holds pointers into an active connection.
#include "idf_driver.h"
#include <string.h>

enum { CAPACITY = CONFIG_CEDARMAC_STA_RECORDS, INTERVAL_US = 100000 };
_Static_assert(sizeof(cedarmac_sta_record_t) == 80, "Station recorder RAM budget");

static struct {
    cedarmac_sta_record_t entries[CAPACITY];
    cedarmac_sta_history_t status;
    unsigned next;
    uint32_t join;
    int64_t sampled;
    idf_stats_t previous;
} history;

void idf_recorder_clear(void)
{
    memset(&history, 0, sizeof(history));
}

static void snapshot(idf_stats_t *s)
{
    *s = (idf_stats_t){.ps_policy = idf.ps, .locks = idf.wake_locks};
    idf_radio_stats(s);
}

esp_err_t idf_recorder_arm(uint32_t freeze_on)
{
    if (freeze_on & ~CEDARMAC_RECORD_ALL) {
        return ESP_ERR_INVALID_ARG;
    }
    history.status = (cedarmac_sta_history_t){.freeze_on = freeze_on};
    history.next = 0;
    if (idf.connected || idf.connecting) {
        snapshot(&history.previous);
        history.sampled = idf_clock_us();
    }
    return ESP_OK;
}

esp_err_t idf_recorder_read(cedarmac_sta_record_t *out, unsigned capacity,
                            cedarmac_sta_history_t *status)
{
    if (!status || (capacity && !out)) {
        return ESP_ERR_INVALID_ARG;
    }
    *status = history.status;
    unsigned n = status->available < capacity ? status->available : capacity;
    status->copied = n;
    unsigned first = history.next + CAPACITY - n;
    for (unsigned i = 0; i < n; ++i) {
        out[i] = history.entries[(first + i) % CAPACITY];
    }
    return ESP_OK;
}

// Association and receive agreement changes can reset individual counters.
static uint32_t delta(unsigned value, unsigned before)
{
    return value >= before ? value - before : value;
}

static void record(int64_t now, unsigned event, uint8_t reason)
{
    idf_stats_t s;
    snapshot(&s);
    const idf_stats_t *p = event == CEDARMAC_RECORD_JOIN ? &s : &history.previous;
    cedarmac_sta_record_t r = {
        .time_us = now, .join = history.join, .events = event, .reason = reason,
        .channel = s.channel, .power_save = s.ps_effective, .queue = s.sta_queue,
        .wait_peak_us = s.sta_wait_peak_us,
        .tx = delta(s.sta_tx, p->sta_tx), .delivered = delta(s.delivered, p->delivered),
        .retries = delta(s.sta_retries, p->sta_retries),
        .unconfirmed = delta(s.sta_failures, p->sta_failures),
        .tx_timeouts = delta(s.sta_timeouts, p->sta_timeouts),
        .collisions = delta(s.sta_collisions, p->sta_collisions),
        .waits = delta(s.sta_waits, p->sta_waits),
        .wait_timeouts = delta(s.sta_wait_timeouts, p->sta_wait_timeouts),
        .queue_drops = delta(s.sta_drops, p->sta_drops),
        .netif_drops = delta(s.netif_drops, p->netif_drops),
        .no_memory = delta(s.sta_nomem, p->sta_nomem) + delta(s.rx_nomem, p->rx_nomem) +
                     delta(s.netif_nomem, p->netif_nomem),
        .rx_skipped = delta(s.rx_skipped, p->rx_skipped),
        .naps = delta(s.naps, p->naps), .missed = delta(s.missed, p->missed),
    };
    if (s.channel != p->channel) r.events |= CEDARMAC_RECORD_CHANNEL;
    if (s.ps_effective != p->ps_effective) r.events |= CEDARMAC_RECORD_PS_CHANGE;
    if (r.tx || r.delivered) r.events |= CEDARMAC_RECORD_TRAFFIC;
    if (r.retries) r.events |= CEDARMAC_RECORD_RETRY;
    if (r.unconfirmed) r.events |= CEDARMAC_RECORD_UNCONFIRMED;
    if (r.tx_timeouts) r.events |= CEDARMAC_RECORD_TX_TIMEOUT;
    if (r.collisions) r.events |= CEDARMAC_RECORD_COLLISION;
    if (r.waits) r.events |= CEDARMAC_RECORD_QUEUE_WAIT;
    if (r.wait_timeouts) r.events |= CEDARMAC_RECORD_WAIT_TIMEOUT;
    if (r.queue_drops) r.events |= CEDARMAC_RECORD_QUEUE_DROP;
    if (r.netif_drops) r.events |= CEDARMAC_RECORD_NETIF_DROP;
    if (r.no_memory) r.events |= CEDARMAC_RECORD_NO_MEMORY;
    if (r.rx_skipped) r.events |= CEDARMAC_RECORD_RX_SKIP;
    if (r.naps) r.events |= CEDARMAC_RECORD_NAP;
    if (r.missed) r.events |= CEDARMAC_RECORD_BEACON_MISS;
    history.previous = s;
    history.sampled = now;
    if (!r.events) {
        return;
    }
    history.entries[history.next] = r;
    history.next = (history.next + 1) % CAPACITY;
    if (history.status.available < CAPACITY) {
        ++history.status.available;
    } else {
        ++history.status.overwritten;
    }
    history.status.frozen = (r.events & history.status.freeze_on) != 0;
}

void idf_recorder_event(unsigned event, uint8_t reason)
{
    if (event == CEDARMAC_RECORD_JOIN) {
        ++history.join;
    }
    if (!history.status.frozen) {
        record(idf_clock_us(), event, reason);
    }
}

void idf_recorder_poll(void)
{
    if (history.status.frozen || !(idf.connected || idf.connecting)) {
        return;
    }
    int64_t now = idf_clock_us();
    if (now - history.sampled >= INTERVAL_US) {
        record(now, 0, 0);
    }
}
