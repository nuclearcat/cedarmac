// SPDX-License-Identifier: MIT
#pragma once

#include "esp_smartconfig.h"

typedef struct {
    uint8_t token, phone[4], mac[6];
    smartconfig_type_t type;
} sc_ack_t;

// Queue at most one lwIP callback. Return true once for each successful
// transmission. Neither a session pointer nor its credentials cross tasks.
bool sc_ack_poll(const sc_ack_t *ack);
void sc_ack_cancel(void);
