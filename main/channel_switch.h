// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t target;
    bool quiet;
    int64_t due_ms, verify_ms;
} channel_switch_t;

// Called only for a validated current-AP beacon or action. The caller
// checks channel policy before accepting the proposed schedule.
bool channel_announcement(channel_switch_t *next, const uint8_t *body, size_t length,
                          bool beacon, uint16_t interval_tu, int64_t now_ms);
