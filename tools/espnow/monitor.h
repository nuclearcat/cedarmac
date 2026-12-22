// SPDX-License-Identifier: MIT
#pragma once

#include "now_frame.h"

// One clear, unicast peer. Recent random values suppress radio retries.
typedef struct {
    uint8_t local[6], peer[6];
    uint32_t recent[32];
    unsigned used, next;
} monitor_t;

enum { MONITOR_TX = 10 + NOW_FRAME };

size_t monitor_encode(const monitor_t *link, uint8_t out[MONITOR_TX], uint32_t random,
                      const uint8_t *data, size_t len);
bool monitor_receive(monitor_t *link, const uint8_t *packet, size_t len, now_message_t *msg);
