// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include "esp_intr_alloc.h"
#include "rx_dma.h"
#include "wmac.h"

// Poll a register for up to 10 ms.
bool esp32_radio_wait(unsigned offset, uint32_t mask, uint32_t expected);
esp_err_t esp32_radio_init(void);
// Called on the same core that installed the ISR. A NULL handle means
// the PHY was initialized but RX has not been started.
esp_err_t esp32_radio_close(intr_handle_t interrupt);
// Wake the calling radio task on RX and TX interrupts.
esp_err_t esp32_radio_enable_rx(intr_handle_t *interrupt);
// Service coalesced interrupts on the radio task, outside the ISR.
void esp32_radio_handle_irq(uint32_t cause);
// Call once per completion batch. True means a PHY power check ran.
bool esp32_radio_tx_complete(void);
// Update the PHY and optionally read back its estimate in dBm.
void esp32_radio_check_noise(int *floor_dbm);
esp_err_t esp32_radio_tune(uint8_t primary, uint8_t secondary);
// The caller must resume the MAC even when the stop times out.
bool esp32_radio_pause(void);
void esp32_radio_resume(void);
// Return descriptors to the MAC. A stalled receiver is restarted, which
// drops the frames still queued. Fails after RX_RESTART_LIMIT restarts in a row.
enum { RX_RESTART_LIMIT = 3 };
esp_err_t esp32_radio_recycle(rx_queue_t *queue, unsigned count);
