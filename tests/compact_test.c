// SPDX-License-Identifier: MIT
// The station-only profile validator and the compiled supplicant must agree.
#include "idf_profile.h"
#include "personal.h"
#include <assert.h>
#include <stdio.h>

static bool send_eapol(void *ctx, const uint8_t *eapol, size_t len)
{
    (void)ctx;
    (void)eapol;
    (void)len;
    assert(0 && "a profile check must never send EAPOL");
    return false;
}

static void omitted(const wifi_config_t *config)
{
    idf_profile_t result;
    assert(idf_profile_prepare(WIFI_IF_STA, config, &result) == ESP_ERR_NOT_SUPPORTED);
    for (size_t i = 0; i < sizeof(result); ++i) {
        assert(!((const uint8_t *)&result)[i]);
    }
}

int main(void)
{
    wifi_config_t config = {.sta = {.ssid = "compact-test", .password = "example-pass",
                                   .threshold.authmode = WIFI_AUTH_WPA2_PSK}};
    idf_profile_t profile;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA2_PSK);
    personal_t *station = personal_create(PERSONAL_WPA2, profile.pmk, false, send_eapol, NULL);
    assert(station && !personal_uses_ft(station));
    personal_destroy(station);

    config.sta.ft_enabled = true;
    omitted(&config);
    assert(!personal_create(PERSONAL_WPA2, profile.pmk, true, send_eapol, NULL));
    config.sta.ft_enabled = false;
    config.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    assert(profile.config.sta.pmf_cfg.required && profile.pwe == CEDAR_SAE_BOTH);
    puts("PASS  Station without 802.11r rejects FT profiles and retains WPA2 and WPA3");
    return 0;
}
