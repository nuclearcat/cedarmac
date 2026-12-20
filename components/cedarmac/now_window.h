// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

// The public interval and window use milliseconds. All radio deadlines
// are absolute esp_timer microseconds. A zero next start restarts the phase.
typedef struct {
    uint16_t interval_ms, window_ms;
    int64_t next, close;
    int64_t tbtt;
    uint32_t beacon_us;
} now_window_t;

typedef struct {
    bool start;       // Post one interval event after releasing the peer lock.
    int64_t edge;     // Next window boundary or radio retry. Zero means no alarm.
    int64_t until;    // Latest PHY wake. Zero keeps it on, INT64_MAX imposes no limit.
} now_plan_t;

bool now_window_full(const now_window_t *w);
// Feed validated beacons of the current BSS only. Zero TU drops the
// previous AP's timing on disconnect, roam or channel change.
void now_window_sync(now_window_t *w, int64_t now, uint64_t tsf, uint16_t tu);
now_plan_t now_window_poll(now_window_t *w, int64_t now);
