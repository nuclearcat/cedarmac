// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// One Neighbor Report element. Use the global operating class for the
// primary channel. A preference of zero explicitly excludes a BTM target.
typedef struct {
    uint32_t bssid_info;
    uint8_t bssid[6], operating_class, channel, phy_type;
    bool has_preference;
    uint8_t preference;
} cedarmac_neighbor_t;

enum { CEDARMAC_MAX_NEIGHBORS = 8 };

// Latest BSS transition exchange for one associated client. A zero
// token means there is no pending or delivered request to report.
typedef struct {
    bool query, answered;
    uint8_t token, reason, candidates;
    uint8_t status, target[6];
} cedarmac_transition_t;

// How the current association obtained its traffic keys.
typedef enum {
    CEDARMAC_FT_NONE,
    CEDARMAC_FT_INITIAL, // FT-PSK with a four-way handshake
    CEDARMAC_FT_HANDOFF, // FT authentication and reassociation
} cedarmac_ft_status_t;
