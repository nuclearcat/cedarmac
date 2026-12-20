// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// All timestamps use esp_timer_get_time(). Zero means no sample.
typedef struct {
    int64_t time_us;
    uint16_t rate_100kbps; // PHY rate, e.g. 650 means 65 Mbit/s.
    uint8_t mcs;          // Meaningful only for HT.
    bool ht, wide, short_gi;
} cedarmac_link_rate_t;

typedef struct {
    cedarmac_link_rate_t tx, rx; // Last ACKed TX and accepted RX unicast data.
    int64_t noise_time_us;        // PHY measurement shared on the home channel.
    uint32_t association;         // Compare only within one Wi-Fi start.
    uint32_t tx_acked, tx_failed, tx_retries, rx_frames;
    int8_t rssi_dbm, noise_floor_dbm;
    uint8_t channel;
} cedarmac_link_quality_t;
