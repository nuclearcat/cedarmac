// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The public interval and window use milliseconds. All radio deadlines
// are absolute esp_timer microseconds. A zero next start restarts the phase.
typedef struct {
    uint16_t interval_ms, window_ms;
    int64_t next;
} now_window_t;

typedef struct {
    bool start;       // Post one interval event after releasing the peer lock.
    int64_t edge;     // Next start or end while awake. Zero means no alarm.
    int64_t until;    // Latest PHY wake. Zero keeps it on, INT64_MAX imposes no limit.
} now_plan_t;

bool now_window_full(const now_window_t *w);
now_plan_t now_window_poll(now_window_t *w, int64_t now);
