// SPDX-License-Identifier: MIT
#pragma once

#include "driver/i2c_master.h"

// Original StickC with an AXP192 and MPU6886, DIO flash, no external load.
// Pass NULL to release the bus after setup. The meter keeps the PMU handle.
esp_err_t stick_quiet(i2c_master_dev_handle_t *pmu);
esp_err_t stick_read(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t *data, size_t n);
esp_err_t stick_update(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t mask, uint8_t value);
