// SPDX-License-Identifier: MIT
#pragma once

#include "neighbor.h"

enum {
    RM_CAPABLE = 1 << 12, RM_CAPABILITIES = 70, RM_NEIGHBORS = 1 << 1,
    RM_ACTION = 5, RM_REQUEST = 4, RM_RESPONSE = 5, RM_IE_LEN = 7,
    NEIGHBOR_IE = 52, NEIGHBOR_MAX_LEN = 18,
};

typedef struct {
    cedarmac_neighbor_t entries[CEDARMAC_MAX_NEIGHBORS];
    unsigned count;
} neighbor_list_t;

// Read a sequence of IEs. Keep only supported channels and validate
// the entire tail even after the fixed-size list is full.
bool neighbors_read(neighbor_list_t *out, const uint8_t *data, size_t len);
bool neighbors_set(neighbor_list_t *out, const cedarmac_neighbor_t *entries,
                   size_t count, const uint8_t own[6]);
size_t neighbors_write(const neighbor_list_t *neighbors, uint8_t *out);

typedef struct {
    bool enabled, supported, queued, pending, automatic;
    uint8_t token;
    uint16_t channels;
    int64_t deadline_ms, refresh_ms;
    // The report includes the dialog token. NULL indicates no response.
    void (*report)(const uint8_t *report, size_t len);
} sta_rrm_t;
