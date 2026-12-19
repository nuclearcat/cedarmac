// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

// Owned by the one radio task. Open with the Wi-Fi module powered.
// Close only when unwinding startup, before disabling that module.
esp_err_t radio_phy_open(void);
void radio_phy_close(void);

// The MAC must be quiescent with its IRQ masked across this pair.
void radio_phy_sleep(void);
esp_err_t radio_phy_wake(void);

// Only open this window with the PHY off and the wake timer armed.
void radio_phy_allow_light_sleep(bool allow);

// Quarter-dBm API request (zero selects the startup default), dBm
// country ceiling and quarter-dBm readback from the calibrated PHY.
void radio_phy_limit(uint8_t requested, int8_t country_dbm);
int8_t radio_phy_power(void);

// Original ESP32 carrier-sense threshold in dBm, owned by the radio task.
void radio_phy_sense(int8_t dbm);
