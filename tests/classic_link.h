// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

// One Classic L2CAP echo channel between the two Wi-Fi test boards.
esp_err_t classic_link_command(const char *command);
