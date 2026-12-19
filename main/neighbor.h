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
