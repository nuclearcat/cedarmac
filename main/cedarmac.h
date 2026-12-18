// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include "esp_err.h"

// Start one station after ESP-NETIF and the default event loop are ready.
// The network profile is selected at build time.
esp_err_t cedarmac_start(void);
// As above, overriding the configured listen interval for this station.
// The AP learns this value (1..65535 beacon periods) at association.
esp_err_t cedarmac_start_with_listen_interval(unsigned beacons);
// Task context after cedarmac_start(). This posts an asynchronous request.
// Enabling sleep requires CONFIG_CEDARMAC_MODEM_SLEEP in the build.
esp_err_t cedarmac_set_modem_sleep(bool enabled);
