// SPDX-License-Identifier: MIT
#pragma once

#include "esp_smartconfig.h"

// Private state of a single, application-initiated provisioning session.
// Track the phone's uplink and the AP's copy separately during discovery.
typedef struct {
    uint8_t phone[6], ap[6];
    uint16_t sequence, first;
    uint8_t matched;
} touch_guide_t;

typedef struct {
    uint8_t data[9 + 64 + 32];
    uint8_t present[14];
    uint8_t high, index, step;
} touch_v1_t;

typedef struct {
    touch_guide_t guides[2];
    uint8_t direction, overhead;
    touch_v1_t v1;
    smartconfig_event_got_ssid_pswd_t event;
} esptouch_t;

typedef enum {
    TOUCH_IGNORE, TOUCH_LOCK, TOUCH_PROGRESS, TOUCH_COMPLETE,
} touch_result_t;

// The caller supplies a validated MAC header and the original MPDU size.
// Neither protocol uses the frame payload.
touch_result_t esptouch_rx(esptouch_t *s, const uint8_t *header, unsigned wire);
