// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

// A single directed link between the two Wi-Fi test boards.
esp_err_t ble_link_command(const char *command);
