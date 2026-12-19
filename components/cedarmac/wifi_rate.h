// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi_types_generic.h"

// The SDK may insert unsupported MCS8/9 entries between the long and
// short GI rates. Only the first eight indices exist on the ESP32.
static inline int wifi_rate_mode(wifi_phy_rate_t rate)
{
    unsigned r = rate;
    if (r <= 7 && r != 4) {
        return WIFI_PHY_MODE_11B;
    }
    if (r >= 8 && r <= 15) {
        return WIFI_PHY_MODE_11G;
    }
    if ((r >= WIFI_PHY_RATE_MCS0_LGI && r <= WIFI_PHY_RATE_MCS7_LGI) ||
        (r >= WIFI_PHY_RATE_MCS0_SGI && r <= WIFI_PHY_RATE_MCS7_SGI)) {
        return WIFI_PHY_MODE_HT20;
    }
    return -1;
}

static inline bool wifi_rate_valid(const wifi_tx_rate_config_t *config)
{
    int mode = wifi_rate_mode(config->rate);
    return !config->dcm && !config->ersu && mode >= 0 && (int)config->phymode == mode;
}

static inline uint8_t wifi_rate_hardware(wifi_phy_rate_t rate)
{
    return rate < WIFI_PHY_RATE_MCS0_SGI ? (unsigned)rate :
           0x18u + rate - WIFI_PHY_RATE_MCS0_SGI;
}
