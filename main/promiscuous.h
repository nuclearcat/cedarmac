// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "wmac.h"

// One radio task owns receive filters, callback storage and DMA.
void promiscuous_init(void (*notify)(void));
void promiscuous_deinit(void);
bool promiscuous_enabled(void);
void promiscuous_sync(wmac_t *mac);
void promiscuous_receive(const uint8_t *bytes, size_t len, uint8_t channel, uint8_t secondary);
