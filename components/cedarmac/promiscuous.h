// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "wmac.h"

// One radio task owns receive filters, callback storage and DMA.
void promiscuous_init(void (*notify)(void));
void promiscuous_deinit(void);
// Attach on start. NULL disables capture without discarding the registered callback.
void promiscuous_radio(void (*notify)(void));
bool promiscuous_enabled(void);
void promiscuous_sync(wmac_t *mac);
// Additional radio-task listener, independent of the public monitor.
void promiscuous_actions(wmac_t *mac, bool on);
void promiscuous_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary);
