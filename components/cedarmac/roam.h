// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The association stays live while visiting another primary. Only
// ROAM_LISTEN receives candidate frames. A selected frame is copied
// out of DMA for the radio task to commit after probe TX completes.
typedef enum {
    ROAM_IDLE, ROAM_HOME, ROAM_BUFFERING, ROAM_DEPART, ROAM_LISTEN,
    ROAM_WAKE, ROAM_WAKING,
} roam_phase_t;

typedef struct {
    roam_phase_t phase;
    uint8_t visiting, target[6];
    bool directed, buffered, probe, cancel;
    uint16_t remaining, preferred;
    int16_t minimum;
    int64_t deadline_ms, expires_ms;
    uint8_t *offer;
    size_t length;
    int8_t rssi;
} roam_scan_t;

typedef struct {
    bool enabled, pinned, measured;
    int8_t threshold, floor;
    uint8_t gain, weak;
    int16_t average; // Quarter dBm.
    int64_t next_ms;
    bool (*tune)(uint8_t channel, bool visiting);
    void (*selected)(const uint8_t *frame, size_t len, int8_t rssi);
} roam_policy_t;
