// SPDX-License-Identifier: MIT
#include "idf_profile.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static idf_profile_t profile;

static void reject(wifi_interface_t role, const wifi_config_t *input, esp_err_t error)
{
    memset(&profile, 0xa5, sizeof(profile));
    assert(idf_profile_prepare(role, input, &profile) == error);
    for (size_t i = 0; i < sizeof(profile); ++i) {
        assert(!((uint8_t *)&profile)[i]);
    }
}

static void enhanced_open(void)
{
    wifi_config_t cfg = {.sta = {.ssid = "enhanced", .threshold.authmode = WIFI_AUTH_OWE}};
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.owe_enabled = true;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_OWE && !profile.pwe && profile.config.sta.owe_enabled);
    assert(idf_profile_pmf(&profile.config.sta.pmf_cfg) == CEDAR_PMF_REQUIRED);
    cfg.sta.ft_enabled = true;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.ft_enabled = false;
    cfg.sta.password[0] = 'x';
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.password[0] = 0;
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_UNSPECIFIED;
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    puts("PASS  Enhanced Open requires explicit OWE, an empty password and protected management frames");

    cfg = (wifi_config_t){.ap = {.ssid = "enhanced", .authmode = WIFI_AUTH_OWE}};
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_OWE && !profile.pwe && profile.config.ap.pmf_cfg.required);
    assert(profile.config.ap.pairwise_cipher == WIFI_CIPHER_TYPE_CCMP);
    cfg.ap.password[0] = 'x';
    reject(WIFI_IF_AP, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.ap.password[0] = 0;
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_TKIP;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_NOT_SUPPORTED);
    puts("PASS  Enhanced Open SoftAP requires CCMP, protected management frames and no credentials");
}

static void keys(void)
{
    // Synthetic public example, independently checked with Python hashlib.
    const char hex[] = "f2f890893d116a1f5a5d1e133e843f41f7835413ac32a7629a942c2966299412";
    wifi_config_t cfg = {.sta = {.ssid = "public-test", .password = "example-pass"}};
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA2_PSK && profile.config.sta.listen_interval == 3);
    assert(profile.pwe == CEDAR_SAE_BOTH);
    assert(idf_profile_pmf(&profile.config.sta.pmf_cfg) == CEDAR_PMF_OPTIONAL);
    cfg.sta.pmf_cfg.required = true;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(idf_profile_pmf(&profile.config.sta.pmf_cfg) == CEDAR_PMF_REQUIRED);
    cfg.sta.pmf_cfg.required = false;
    uint8_t expected[32];
    memcpy(expected, profile.pmk, sizeof(expected));
    cfg.sta.listen_interval = UINT16_MAX;
    memcpy(cfg.sta.password, hex, sizeof(cfg.sta.password));
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA2_PSK && profile.config.sta.listen_interval == UINT16_MAX);
    assert(profile.pwe == CEDAR_SAE_OFF);
    assert(!memcmp(profile.config.sta.password, hex, sizeof(cfg.sta.password)));
    assert(!memcmp(expected, profile.pmk, sizeof(expected)));
    cfg.sta.ft_enabled = true;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA2_PSK && profile.config.sta.ft_enabled);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.ft_enabled = false;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA_PSK);
    assert(idf_profile_pmf(&profile.config.sta.pmf_cfg) == CEDAR_PMF_OFF);
    cfg.sta.pmf_cfg.required = true;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.pmf_cfg.required = false;
    cfg.sta.password[63] = 'g';
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.sta.password[7] = 0;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.sta.password[0] = 0;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA3_PSK;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg = (wifi_config_t){.ap = {.ssid = "public-test", .password = "example-pass",
                                .authmode = WIFI_AUTH_WPA2_PSK}};
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(profile.config.ap.pairwise_cipher == WIFI_CIPHER_TYPE_CCMP);
    assert(idf_profile_pmf(&profile.config.ap.pmf_cfg) == CEDAR_PMF_OPTIONAL);
    cfg.ap.pmf_cfg.required = true;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(idf_profile_pmf(&profile.config.ap.pmf_cfg) == CEDAR_PMF_REQUIRED);
    cfg.ap.pmf_cfg.required = false;
    assert(!memcmp(expected, profile.pmk, sizeof(expected)));
    cfg.ap.authmode = WIFI_AUTH_OPEN;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_TKIP;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_NOT_SUPPORTED);
    puts("PASS  ESP-IDF station and AP key formats, strict security choices and error cleanup");
}

static void sae_station(void)
{
    wifi_config_t cfg = {.sta = {.ssid = "group19", .password = "test phrase",
                                 .threshold.authmode = WIFI_AUTH_WPA3_PSK}};
    for (int i = 0; i <= WPA3_SAE_PWE_BOTH; ++i) {
        cfg.sta.sae_pwe_h2e = i;
        assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
        assert(profile.auth == WIFI_AUTH_WPA3_PSK && profile.config.sta.pmf_cfg.required);
        assert(profile.pwe == (i ? (cedar_sae_pwe_t)i : CEDAR_SAE_BOTH));
        assert(!memcmp(profile.pmk, (uint8_t[32]){0}, 32));
    }
    cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    cfg.sta.password[5] = 0;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA3_PSK && profile.config.sta.pmf_cfg.required);
    cfg.sta.sae_pwe_h2e = (wifi_sae_pwe_method_t)99;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_INVALID_ARG);
    cfg.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    cfg.sta.sae_pk_mode = WPA3_SAE_PK_MODE_ONLY;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.sae_pk_mode = WPA3_SAE_PK_MODE_DISABLED;
    cfg.sta.sae_h2e_identifier[0] = 'p';
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.sae_h2e_identifier[0] = 0;
    cfg.sta.ft_enabled = true;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.auth == WIFI_AUTH_WPA3_PSK && profile.config.sta.ft_enabled &&
           profile.config.sta.pmf_cfg.required);
    cfg.sta.ft_enabled = false;
    memset(cfg.sta.password, 'a', 64);
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.sta.password[63] = 0;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    puts("PASS  SAE station thresholds require PMF and a password, reject unsupported extensions and raw PSKs");
}

static void sae_ap(void)
{
    wifi_config_t cfg = {.ap = {.ssid = "sae-ap", .password = "test",
                                .authmode = WIFI_AUTH_WPA3_PSK}};
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(profile.pwe == CEDAR_SAE_BOTH && profile.config.ap.pmf_cfg.required);
    assert(profile.config.ap.pairwise_cipher == WIFI_CIPHER_TYPE_CCMP);
    assert(!memcmp(profile.pmk, (uint8_t[32]){0}, 32));
    cfg.ap.authmode = WIFI_AUTH_WPA2_WPA3_PSK;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_PASSWORD);
    memcpy(cfg.ap.password, "test phrase", 12);
    cfg.ap.sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(profile.pwe == CEDAR_SAE_H2E && !profile.config.ap.pmf_cfg.required);
    assert(profile.config.ap.pmf_cfg.capable && memcmp(profile.pmk, (uint8_t[32]){0}, 32));
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_TKIP;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.ap.pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
    memset(cfg.ap.password, '1', 64);
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.ap.authmode = WIFI_AUTH_WPA3_PSK;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_PASSWORD);
    cfg.ap.password[0] = 0;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_PASSWORD);
    puts("PASS  WPA3 AP defaults to required PMF and CCMP, transition mode also prepares a PSK");
}

static void profiles(void)
{
    wifi_config_t cfg = {0};
    reject(WIFI_IF_STA, NULL, ESP_ERR_INVALID_ARG);
    reject(WIFI_IF_MAX, &cfg, ESP_ERR_WIFI_IF);
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_SSID);
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_SSID);
    memset(cfg.sta.ssid, 's', 32);
    cfg.sta.channel = 13;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(strlen(profile.ssid) == 32 && profile.auth == WIFI_AUTH_OPEN);
    assert(!memcmp(profile.config.sta.ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid)));
    cfg.sta.ft_enabled = true;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.ft_enabled = false;
    puts("PASS  FT station option accepts WPA2 credentials and rejects open or legacy WPA profiles");
    cfg.sta.channel = 14;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_INVALID_ARG);
    cfg.sta.channel = 0;
    cfg.sta.bssid_set = true;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_MAC);
    cfg.sta.bssid[0] = 1;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_WIFI_MAC);
    cfg.sta.bssid[0] = 2;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SECURITY;
    cfg.sta.failure_retry_cnt = 255;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.config.sta.sort_method == WIFI_CONNECT_AP_BY_SECURITY &&
           profile.config.sta.failure_retry_cnt == 255 && profile.config.sta.pmf_cfg.capable);
    cfg.sta.sort_method = 99;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    cfg.sta.scan_method = WIFI_FAST_SCAN;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.config.sta.scan_method == WIFI_FAST_SCAN && profile.config.sta.failure_retry_cnt == 255);
    cfg.sta.scan_method = 99;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.failure_retry_cnt = 0;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.config.sta.scan_method == WIFI_ALL_CHANNEL_SCAN);
    puts("PASS  Both scan methods preserve the full retry count and reject invalid scan settings");
    cfg.sta.pmf_cfg.required = true;
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    cfg = (wifi_config_t){.ap = {.ssid = "short text", .ssid_len = 5}};
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(!strcmp(profile.ssid, "short") && profile.config.ap.max_connection == 4 &&
           profile.config.ap.beacon_interval == 100 && profile.config.ap.channel == 1);
    cfg.ap.ssid_len = 33;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_SSID);
    cfg.ap.ssid_len = 32;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_WIFI_SSID);
    cfg.ap.ssid_len = 0;
    cfg.ap.channel = 13;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    cfg.ap.channel = 14;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    cfg.ap.channel = 11;
    cfg.ap.max_connection = 5;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    cfg.ap.max_connection = 4;
    cfg.ap.dtim_period = 10;
    cfg.ap.beacon_interval = 60000;
    cfg.ap.gtk_rekey_interval = 65535;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(profile.config.ap.beacon_interval == 60000 && profile.config.ap.dtim_period == 10 &&
           profile.config.ap.gtk_rekey_interval == 65535);
    cfg.ap.dtim_period = 11;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    cfg.ap.dtim_period = 1;
    cfg.ap.gtk_rekey_interval = 59;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    cfg.ap.gtk_rekey_interval = 60;
    cfg.ap.beacon_interval = 150;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    cfg.ap.beacon_interval = 60100;
    reject(WIFI_IF_AP, &cfg, ESP_ERR_INVALID_ARG);
    puts("PASS  ESP-IDF configuration limits, defaults, bounded SSIDs and BSSID validation");
}

static void reused_buffers(void)
{
    // Reusing a longer configuration can leave old bytes after a
    // terminator or an explicit SSID length.
    wifi_config_t cfg = {.sta = {.ssid = "old-name", .password = "old-passphrase"}};
    memcpy(cfg.sta.ssid, "new", 4);
    cfg.sta.password[0] = 0;
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(!memcmp(profile.config.sta.ssid, (uint8_t[32]){"new"}, 32));
    assert(!memcmp(profile.config.sta.password, (uint8_t[64]){0}, 64));
    cfg = (wifi_config_t){.ap = {.ssid = "name-extra", .ssid_len = 4,
                                .password = "example-longer", .authmode = WIFI_AUTH_WPA2_PSK}};
    cfg.ap.password[8] = 0;
    assert(idf_profile_prepare(WIFI_IF_AP, &cfg, &profile) == ESP_OK);
    assert(!memcmp(profile.config.ap.ssid, (uint8_t[32]){"name"}, 32));
    assert(!memcmp(profile.config.ap.password, (uint8_t[64]){"example-"}, 64));
    idf_profile_clear(&profile);
    puts("PASS  Reused ESP-IDF profile buffers discard stale name and password bytes");
}

int main(void)
{
    wifi_config_t cfg = {.sta = {.ssid = "mbo", .mbo_enabled = true}};
#ifdef CONFIG_CEDARMAC_MBO
    assert(idf_profile_prepare(WIFI_IF_STA, &cfg, &profile) == ESP_OK);
    assert(profile.config.sta.rm_enabled && profile.config.sta.btm_enabled && profile.config.sta.mbo_enabled);
    cfg.sta.bssid_set = true;
    cfg.sta.bssid[0] = 2;
#endif
    reject(WIFI_IF_STA, &cfg, ESP_ERR_NOT_SUPPORTED);
    puts("PASS  ESP-IDF MBO opt-in, automatic RRM and BTM, and BSSID policy");
    keys();
    enhanced_open();
    sae_station();
    sae_ap();
    profiles();
    reused_buffers();
}
