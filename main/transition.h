// SPDX-License-Identifier: MIT
#pragma once

#include "reports.h"
#include "roam.h"

enum {
    EXT_CAPS_IE = 127, EXT_BSS_TRANSITION = 1 << 3, BTM_IE_LEN = 5,
    WNM_ACTION = 10, WNM_QUERY = 6, WNM_REQUEST = 7, WNM_RESPONSE = 8,
    BTM_LIST = 1, BTM_ABRIDGED = 2, BTM_IMMINENT = 4, BTM_TERMINATION = 8, BTM_ESS_LEAVE = 16,
    BTM_ACCEPT = 0, BTM_DECLINE = 1, BTM_NO_TARGET = 7,
};

typedef enum {
    BTM_IDLE, BTM_QUERY, BTM_WAIT, BTM_PICK, BTM_VERIFY, BTM_REPLY, BTM_ACK, BTM_MOVE,
} btm_phase_t;

typedef struct {
    bool enabled, supported, listed;
    btm_phase_t phase;
    uint8_t sequence, token, reason, status;
    int64_t deadline_ms, valid_ms;
    neighbor_list_t candidates;
    // The checked frame survives the return to the original AP for
    // the response. It is released on commit, timeout or cancellation.
    roam_scan_t selected;
} sta_btm_t;
