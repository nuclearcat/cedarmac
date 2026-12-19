// SPDX-License-Identifier: MIT
#pragma once

#include "esp32_radio.h"
#include "esp_timer.h"

// Only the radio task can gate the PHY. Supply its notification timer
// and current RX head after draining all transmit queues.
typedef struct {
    esp_timer_handle_t timer;
    intr_handle_t interrupt;
    const mac_desc_t *head;
    bool light_sleep;
} radio_wait_t;

// Return microseconds with the PHY off, zero for a skipped wait, or -1
// if the MAC did not quiesce. In all cases the MAC is running on return.
int64_t radio_wait_off(const radio_wait_t *wait, int64_t until, uint32_t *cause);
