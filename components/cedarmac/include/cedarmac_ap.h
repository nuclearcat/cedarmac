// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A snapshot of one live SoftAP association. No addresses or packet data.
typedef struct {
    uint32_t association;
    uint32_t accepted, buffered, deferred, dropped_full, no_memory, source_left;
    uint32_t tim_beacons, polls, poll_releases;
    uint32_t attempts, retries, acked, failed, tx_errors;
    uint8_t depth, peak;
    bool asleep, in_flight;
} cedarmac_ap_stats_t;
