// SPDX-License-Identifier: MIT
#pragma once
#include "esp_wifi.h"

void relay_profile(wifi_config_t *sta, wifi_config_t *ap, uint16_t *discovery_port);
