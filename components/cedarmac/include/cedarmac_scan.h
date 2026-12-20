// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"

enum { CEDARMAC_SCAN_MAX_SSIDS = 4 };
typedef struct {
    char ssid[33]; // Nonempty, NUL terminated. Up to 32 bytes.
    bool directed; // Allow this name in active probes, including when absent.
} cedarmac_scan_ssid_t;
