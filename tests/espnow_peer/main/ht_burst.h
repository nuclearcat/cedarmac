// SPDX-License-Identifier: MIT
#pragma once

#include "esp_err.h"
#include <stdint.h>

// Run on the reference AP, targeting only its own DHCP client.
esp_err_t ht_burst(uint32_t client, unsigned requests, unsigned *received);
