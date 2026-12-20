// SPDX-License-Identifier: MIT
// The station-only profile validator and the compiled supplicant must agree.
#include "idf_profile.h"
#include "personal.h"
#include "scan_auth.h"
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
    omitted(&(wifi_config_t){.sta = {.ssid = "enhanced", .owe_enabled = true,
                                    .threshold.authmode = WIFI_AUTH_OWE}});
    assert(!personal_create(PERSONAL_OWE, NULL, false, send_eapol, NULL));
    idf_profile_t profile;
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA2_PSK);
    personal_t *station = personal_create(PERSONAL_WPA2, profile.pmk, false, send_eapol, NULL);
    assert(station && !personal_uses_ft(station));
#ifdef CONFIG_CEDARMAC_STA_NO_SAE
    assert(profile.pwe == CEDAR_SAE_OFF);
    const uint8_t psk[] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                           1, 0, 0, 15, 172, 2, 128, 0};
    const uint8_t mixed[] = {48, 24, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                             2, 0, 0, 15, 172, 2, 0, 15, 172, 8, 128, 0};
    personal_ies_t offer = {.rsn = psk};
    assert(personal_compatible(station, &offer));
    offer.rsn = mixed;
    scan_auth_t auth;
    assert(scan_auth(&offer, &auth) && auth.psk && auth.sae);
    assert(!personal_compatible(station, &offer));
    assert(!personal_set_sae(station, CEDAR_SAE_BOTH, config.sta.password, 12, NULL));
#endif
    personal_destroy(station);

    config.sta.ft_enabled = true;
#ifdef CONFIG_CEDARMAC_STA_NO_FT
    omitted(&config);
    assert(!personal_create(PERSONAL_WPA2, profile.pmk, true, send_eapol, NULL));
#else
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    station = personal_create(PERSONAL_WPA2, profile.pmk, true, send_eapol, NULL);
    assert(station);
    personal_destroy(station);
#endif
    config.sta.ft_enabled = false;
    config.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
#ifdef CONFIG_CEDARMAC_STA_NO_SAE
    omitted(&config);
    assert(!personal_create(PERSONAL_WPA3, NULL, false, send_eapol, NULL));
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    omitted(&config);
    config.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    config.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    omitted(&config);
    puts("PASS  Station without SAE identifies and skips transition networks and rejects WPA3 profiles");
#else
    assert(idf_profile_prepare(WIFI_IF_STA, &config, &profile) == ESP_OK);
    assert(profile.config.sta.pmf_cfg.required && profile.pwe == CEDAR_SAE_BOTH);
    puts("PASS  Station without 802.11r rejects FT profiles and retains WPA2 and WPA3");
#endif
    return 0;
}
