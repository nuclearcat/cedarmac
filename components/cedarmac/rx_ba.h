// SPDX-License-Identifier: MIT
#pragma once

#include "rx_window.h"

// A NULL peer clears just the selected receive Block ACK slot.
typedef bool (*rx_ba_config_t)(unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start);

typedef struct {
    rx_window_t window;
    uint8_t tid, token, aid, slot; // AID zero on a station, client AID at an AP.
    uint16_t start, timeout_tu;
    int64_t last_ms;
} rx_ba_t;

typedef struct {
    rx_ba_t *slots;
    unsigned count;
    rx_ba_config_t configure;
    rx_release_t release;
    void *ctx;
} rx_ba_policy_t;

rx_ba_t *rx_ba_find(rx_ba_t *slots, unsigned count, uint8_t aid, uint8_t tid);
// The caller validates the action header, protection and minimum length.
// Write the nine-byte ADDBA response body. Return only a newly created
// agreement so it can be rolled back if the response cannot be queued.
rx_ba_t *rx_ba_answer(const rx_ba_policy_t *policy, uint8_t aid, const uint8_t *request,
                      uint8_t *body, int64_t now);
void rx_ba_bar(rx_ba_t *ba, uint16_t control, uint16_t start, int64_t now);
// Release expired gaps. True when the agreement itself has timed out.
bool rx_ba_poll(rx_ba_t *ba, int64_t now);
void rx_ba_finish(rx_ba_t *ba, rx_ba_config_t configure, int64_t now);
void rx_ba_clear(rx_ba_t *ba, rx_ba_config_t configure);
