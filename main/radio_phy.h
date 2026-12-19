// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"

// Owned by the one radio task. Open with the Wi-Fi module powered.
// Close only when unwinding startup, before disabling that module.
esp_err_t radio_phy_open(void);
void radio_phy_close(void);

// The MAC must be quiescent with its IRQ masked across this pair.
void radio_phy_sleep(void);
esp_err_t radio_phy_wake(void);
