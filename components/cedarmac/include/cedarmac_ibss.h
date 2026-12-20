// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t ssid[32], ssid_len; // 1..32 bytes
    uint8_t channel;            // 1..11, subject to the current country
    uint8_t bssid[6];           // Optional locally administered unicast address
    bool create;                // Create only if no compatible beacon arrives
} cedarmac_ibss_config_t;

typedef struct {
    bool active, created;
    uint8_t channel, bssid[6], peers;
    uint16_t interval_tu;
    uint64_t tsf_us;
    uint32_t beacons_rx, beacons_tx, suppressed, clock_updates;
    uint32_t data_rx, duplicates, unicast_acked, unicast_failed;
} cedarmac_ibss_status_t;
