// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// One record may describe multiple changes in a sampling interval.
enum {
    CEDARMAC_RECORD_JOIN         = 1u << 0,
    CEDARMAC_RECORD_CONNECTED    = 1u << 1,
    CEDARMAC_RECORD_DISCONNECTED = 1u << 2,
    CEDARMAC_RECORD_TRAFFIC      = 1u << 3,
    CEDARMAC_RECORD_RETRY        = 1u << 4,
    CEDARMAC_RECORD_UNCONFIRMED  = 1u << 5,
    CEDARMAC_RECORD_TX_TIMEOUT   = 1u << 6,
    CEDARMAC_RECORD_QUEUE_WAIT   = 1u << 7,
    CEDARMAC_RECORD_WAIT_TIMEOUT = 1u << 8,
    CEDARMAC_RECORD_QUEUE_DROP   = 1u << 9,
    CEDARMAC_RECORD_NETIF_DROP   = 1u << 10,
    CEDARMAC_RECORD_NO_MEMORY    = 1u << 11,
    CEDARMAC_RECORD_RX_SKIP      = 1u << 12,
    CEDARMAC_RECORD_NAP          = 1u << 13,
    CEDARMAC_RECORD_BEACON_MISS  = 1u << 14,
    CEDARMAC_RECORD_PS_CHANGE    = 1u << 15,
    CEDARMAC_RECORD_CHANNEL      = 1u << 16,
    CEDARMAC_RECORD_COLLISION    = 1u << 17,
    CEDARMAC_RECORD_ALL          = (1u << 18) - 1,
};

typedef struct {
    int64_t time_us;  // esp_timer_get_time() at sample time.
    uint32_t join;    // Increments on a new connection attempt or roam.
    uint32_t events;  // CEDARMAC_RECORD_* bits.
    // Changes over the interval. A new join or rearm resets the baseline.
    uint32_t tx, delivered, retries, unconfirmed, tx_timeouts, collisions;
    uint32_t waits, wait_timeouts, queue_drops, netif_drops, no_memory;
    uint32_t rx_skipped, naps, missed;
    // Current state. The peak wait covers the entire Wi-Fi start.
    uint32_t wait_peak_us;
    uint8_t queue, channel, power_save, reason; // Reason only on disconnect.
} cedarmac_sta_record_t;

typedef struct {
    uint32_t freeze_on, overwritten;
    unsigned available, copied;
    bool frozen;
} cedarmac_sta_history_t;
