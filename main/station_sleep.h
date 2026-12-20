// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"

// Example for a single application-owned, connected station. The caller
// owns the timer wake source and chooses when to reconnect after restart.
// These calls must run outside the Wi-Fi and event-loop tasks.
esp_err_t station_light_sleep(uint64_t duration_us);
esp_err_t station_deep_sleep(uint64_t duration_us);

// Call once on boot for the same station profile. Returns zero on a
// cold boot, a different wake source or an invalid or disallowed hint.
// A nonzero result can be assigned to wifi_sta_config_t.channel before
// esp_wifi_set_config(). Keep the normal scan and authentication policy.
uint8_t station_wake_channel(void);
