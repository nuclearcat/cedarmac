// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"
#include "pmf.h"
#include "sae_exchange.h"

typedef struct {
    wifi_config_t config;
    char ssid[33];
    wifi_auth_mode_t auth;
    cedar_sae_pwe_t pwe;
    uint8_t pmk[32];
    cedar_pmksa_t session;
    bool ap_ft;
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    bool ap_default_limit;
#endif
#ifdef CONFIG_CEDARMAC_AP_RELAY
    bool ap_relay;
#endif
    uint8_t domain[2];
} idf_profile_t;

// Resolve and validate user input before replacing the active profile.
// The caller runs the password derivation outside the radio task.
esp_err_t idf_profile_prepare(wifi_interface_t role, const wifi_config_t *input,
                              idf_profile_t *out);
void idf_profile_clear(idf_profile_t *profile);
bool idf_unicast(const uint8_t addr[6]);
cedar_pmf_t idf_profile_pmf(const wifi_pmf_config_t *pmf);
