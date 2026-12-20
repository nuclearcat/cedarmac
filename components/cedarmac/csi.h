// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "wmac.h"

void csi_init(void (*notify)(void));
void csi_deinit(void);
// Attach on start. NULL disables capture without discarding the registered callback.
void csi_radio(void (*notify)(void));
bool csi_enabled(void);
void csi_sync(wmac_t *mac);
void csi_retune(void);

// Consume the optional training fields before normal RX processing.
// On return the PPDU starts at the adjusted pointer. A rejected DMA
// layout yields NULL and zero length, and must still be recycled.
void csi_receive(uint8_t **bytes, size_t *len, uint8_t channel, uint8_t secondary);
