// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// A scan never owns the DMA bytes. Confirm a selected BSSID on its
// primary channel before acting on the AP's current security and HT IEs.
enum { STA_MAX_CANDIDATES = 8 };
typedef struct {
    uint8_t bssid[6], channel, rank;
    int8_t rssi;
} sta_candidate_t;

typedef struct {
    sta_candidate_t list[STA_MAX_CANDIDATES];
    uint8_t count;
    bool confirming;
} sta_candidates_t;

void sta_rank_offer(sta_candidates_t *set, const uint8_t bssid[6], uint8_t channel,
                    int8_t rssi, uint8_t rank);
static inline void sta_rank(sta_candidates_t *set, const uint8_t bssid[6], uint8_t channel, int8_t rssi)
{
    sta_rank_offer(set, bssid, channel, rssi, 0);
}
// Start a confirmation visit or advance past an AP that disappeared.
uint8_t sta_next_candidate(sta_candidates_t *set);
