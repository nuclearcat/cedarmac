// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"
#include <stdio.h>

// A snapshot crosses from the radio task to the caller. It contains no
// live DMA references, addresses, credentials or other profile data.
typedef struct {
    unsigned rx_pool, sta_queue, ap_queue, sta_drops, ap_drops;
    unsigned sta_rx, sta_tx, sta_retries, ap_rx, ap_tx_done, ap_beacons;
    unsigned channel, secondary, tx_busy, rx_invalid, rx_chains;
    unsigned sta_waits, netif_drops, rx_skipped, rx_nomem;
    unsigned rx_skip_bar, rx_skip_timeout;
    unsigned sta_wait_peak_us, sta_wait_timeouts, sta_nomem, netif_nomem;
    unsigned rx_ampdu, rx_ba_window, tx_acked, tx_ba_acked, tx_amsdu, delivered;
    unsigned tx_ba_active, tx_ba_confirmed, rx_ba_active, rx_ba_received, reassembled;
    unsigned sta_failures, sta_collisions, sta_timeouts, ap_failures, ap_discarded;
    unsigned ps_policy, ps_effective, locks, naps, buffered, missed, wake_failures, tim_retries;
    uint64_t off_us, longest_us;
#ifdef CONFIG_CEDARMAC_UAPSD
    unsigned uapsd, triggers, service_frames, service_ends, service_wakes;
#endif
} idf_stats_t;

esp_err_t idf_stats_write(FILE *out, uint32_t modules, const idf_stats_t *s);
