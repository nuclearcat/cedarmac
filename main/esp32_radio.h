// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include "esp_intr_alloc.h"
#include "rx_dma.h"
#include "wmac.h"

esp_err_t esp32_radio_init(void);
// Wake the calling radio task on RX and TX interrupts.
esp_err_t esp32_radio_enable_rx(intr_handle_t *interrupt);
esp_err_t esp32_radio_tune(uint8_t primary, uint8_t secondary);
// The caller must resume the MAC even when the stop times out.
bool esp32_radio_pause(void);
void esp32_radio_resume(void);
esp_err_t esp32_radio_recycle(rx_queue_t *queue, unsigned count);
