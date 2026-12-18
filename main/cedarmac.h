// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include "esp_err.h"

// Start one station after ESP-NETIF and the default event loop are ready.
// The network profile is selected at build time.
esp_err_t cedarmac_start(void);
// Task context after cedarmac_start(). This posts an asynchronous request.
// Enabling sleep requires CONFIG_CEDARMAC_MODEM_SLEEP in the build.
esp_err_t cedarmac_set_modem_sleep(bool enabled);
