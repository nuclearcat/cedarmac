// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

// Global operating class 81. Bit n in reported selects channel n (1..13).
// Preference 0 excludes the channel, 1 is non-preferred, 255 preferred.
// Reason values follow enum non_pref_chan_reason from esp_mbo.h.
typedef struct {
    uint16_t reported;
    uint8_t preference[14], reason[14];
} cedarmac_mbo_channels_t;

typedef struct {
    cedarmac_mbo_channels_t channels;
    uint8_t cellular; // 1 available, 2 unavailable, 3 unsupported
    uint8_t token;    // Last WNM update. Zero for the initial association.
} cedarmac_mbo_peer_t;

typedef enum {
    CEDARMAC_MBO_DISABLED,
    CEDARMAC_MBO_ACCEPT,
    CEDARMAC_MBO_DISALLOW_UNSPECIFIED,
    CEDARMAC_MBO_DISALLOW_FULL,
    CEDARMAC_MBO_DISALLOW_INTERFERENCE,
    CEDARMAC_MBO_DISALLOW_OVERLOAD,
    CEDARMAC_MBO_DISALLOW_RSSI,
} cedarmac_mbo_policy_t;
