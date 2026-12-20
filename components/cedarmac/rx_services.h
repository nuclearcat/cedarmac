// SPDX-License-Identifier: MIT
#pragma once

#include "wmac.h"
#include <stddef.h>

// Shared by the station, SoftAP and fixed-channel workers. The radio
// task owns each completed buffer until all consumers have returned.
void rx_services_init(void (*notify)(void));
void rx_services_deinit(void);
// Attach on start. NULL disables capture without discarding the registered callback.
void rx_services_radio(void (*notify)(void));
bool rx_services_active(void);
void rx_services_sync(wmac_t *mac);
void rx_services_read(uint8_t **bytes, size_t *len, uint8_t channel, uint8_t secondary);
