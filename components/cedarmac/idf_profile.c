// SPDX-License-Identifier: MIT
#include "idf_profile.h"
#include "profile_key.h"
#include "station.h"
#ifndef CONFIG_CEDARMAC_STA_ONLY
#include "softap.h"
#endif
#include <string.h>

bool idf_unicast(const uint8_t addr[6])
{
    return addr && !(addr[0] & 1) && memcmp(addr, (uint8_t[6]){0}, 6);
}

void idf_profile_clear(idf_profile_t *profile)
{
    volatile uint8_t *p = (volatile uint8_t *)profile;
    for (unsigned i = 0; i < sizeof(*profile); ++i) {
        p[i] = 0;
    }
}

// A caller can reuse a config struct without clearing the old tails.
// Keep esp_wifi_get_config from exposing bytes outside the new values.
static void clear_padding(uint8_t ssid[STA_MAX_SSID], size_t len, uint8_t password[64])
{
    if (len < STA_MAX_SSID) {
        memset(ssid + len, 0, STA_MAX_SSID - len);
    }
    size_t used = strnlen((const char *)password, 64);
    if (used < 64) {
        memset(password + used, 0, 64 - used);
    }
}

cedar_pmf_t idf_profile_pmf(const wifi_pmf_config_t *pmf)
{
    return pmf->required ? CEDAR_PMF_REQUIRED : pmf->capable ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
}

#ifndef CONFIG_CEDARMAC_STA_NO_SAE
static cedar_sae_pwe_t password_method(wifi_sae_pwe_method_t method)
{
    switch (method) {
    case WPA3_SAE_PWE_HUNT_AND_PECK: return CEDAR_SAE_HUNT;
    case WPA3_SAE_PWE_HASH_TO_ELEMENT: return CEDAR_SAE_H2E;
    case WPA3_SAE_PWE_UNSPECIFIED:
    case WPA3_SAE_PWE_BOTH: return CEDAR_SAE_BOTH;
    default: return CEDAR_SAE_OFF;
    }
}
#endif

static esp_err_t station(idf_profile_t *p, const wifi_sta_config_t *in)
{
    size_t n = strnlen((const char *)in->ssid, sizeof(in->ssid));
    if (!n) {
        return ESP_ERR_WIFI_SSID;
    }
    if (in->channel > 13 || in->threshold.rssi > 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (in->bssid_set && !idf_unicast(in->bssid)) {
        return ESP_ERR_WIFI_MAC;
    }
#ifdef CONFIG_CEDARMAC_STA_NO_FT
    if (in->ft_enabled) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    bool owe = in->owe_enabled;
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
    if (owe && (in->threshold.authmode != WIFI_AUTH_OWE || in->password[0] ||
                in->sae_pwe_h2e != WPA3_SAE_PWE_UNSPECIFIED)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#else
    if (owe) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    if ((in->pmf_cfg.required && !owe && (!in->password[0] || in->threshold.authmode == WIFI_AUTH_WPA_PSK)) ||
        in->sae_pk_mode == WPA3_SAE_PK_MODE_ONLY || in->sae_h2e_identifier[0] ||
        (in->ft_enabled && (!in->password[0] || in->threshold.authmode == WIFI_AUTH_WPA_PSK)) ||
#ifndef CONFIG_CEDARMAC_MBO
        in->mbo_enabled ||
#endif
        ((in->btm_enabled || in->mbo_enabled) && in->bssid_set) || in->transition_disable ||
        (in->scan_method != WIFI_FAST_SCAN && in->scan_method != WIFI_ALL_CHANNEL_SCAN) ||
        (in->sort_method != WIFI_CONNECT_AP_BY_SIGNAL && in->sort_method != WIFI_CONNECT_AP_BY_SECURITY) ||
        (in->failure_retry_cnt && in->scan_method != WIFI_ALL_CHANNEL_SCAN)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    wifi_auth_mode_t requested = in->threshold.authmode;
    // Both WPA3 thresholds have the same rank in ESP-IDF. A WPA2 minimum
    // accepts both generations and prefers SAE when the AP advertises it.
    bool strict = requested == WIFI_AUTH_WPA3_PSK || requested == WIFI_AUTH_WPA2_WPA3_PSK;
#ifdef CONFIG_CEDARMAC_STA_NO_SAE
    if (strict || in->sae_pwe_h2e != WPA3_SAE_PWE_UNSPECIFIED) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    if (!strict && !owe && requested != WIFI_AUTH_OPEN && requested != WIFI_AUTH_WPA_PSK &&
        requested != WIFI_AUTH_WPA2_PSK && requested != WIFI_AUTH_WPA_WPA2_PSK) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    p->config.sta = *in;
#ifdef CONFIG_CEDARMAC_MBO
    if (in->mbo_enabled) {
        p->config.sta.rm_enabled = true;
        p->config.sta.btm_enabled = true;
    }
#endif
    clear_padding(p->config.sta.ssid, n, p->config.sta.password);
    memcpy(p->ssid, in->ssid, n);
    if (owe) {
        p->auth = WIFI_AUTH_OWE;
    } else if (!in->password[0]) {
        if (requested != WIFI_AUTH_OPEN) {
            return ESP_ERR_WIFI_PASSWORD;
        }
        p->auth = WIFI_AUTH_OPEN;
    } else {
        // A password never falls back to an open network. Legacy WPA
        // requires an explicit choice even on a mixed-mode network.
        p->auth = strict ? WIFI_AUTH_WPA3_PSK :
                  requested == WIFI_AUTH_WPA_PSK ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_WPA2_PSK;
        size_t len = strnlen((const char *)in->password, sizeof(in->password));
        if (strict ? len == 64 : !profile_key(p->ssid, in->password, p->pmk)) {
            return ESP_ERR_WIFI_PASSWORD;
        }
        if (p->auth != WIFI_AUTH_WPA_PSK && len < 64) {
#ifndef CONFIG_CEDARMAC_STA_NO_SAE
            p->pwe = password_method(in->sae_pwe_h2e);
            if (!p->pwe) {
                return ESP_ERR_INVALID_ARG;
            }
#endif
            if ((unsigned)in->sae_pk_mode > WPA3_SAE_PK_MODE_DISABLED) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    if (strict || owe) {
        p->config.sta.pmf_cfg.required = true;
    }
    // ESP-IDF reports station capability even on an open profile.
    // Only protected associations instantiate the supplicant.
    p->config.sta.pmf_cfg.capable = p->auth != WIFI_AUTH_WPA_PSK;
    if (!in->listen_interval) {
        p->config.sta.listen_interval = 3;
    }
    return ESP_OK;
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
static esp_err_t access_point(idf_profile_t *p, const wifi_ap_config_t *in)
{
    size_t n = in->ssid_len ? in->ssid_len : strnlen((const char *)in->ssid, sizeof(in->ssid));
    if (!n || n > sizeof(in->ssid) || memchr(in->ssid, 0, n)) {
        return ESP_ERR_WIFI_SSID;
    }
    if (in->channel > STA_MAX_CHANNEL || in->max_connection > SOFTAP_MAX_CLIENTS ||
        in->ssid_hidden > 1 ||
        !softap_timing_valid(in->beacon_interval, in->dtim_period, in->gtk_rekey_interval)) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((in->pmf_cfg.required && in->authmode == WIFI_AUTH_OPEN) ||
        in->ftm_responder ||
        in->wpa3_compatible_mode || in->transition_disable || in->sae_ext ||
        in->bss_max_idle_cfg.period || in->bss_max_idle_cfg.protected_keep_alive) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    p->config.ap = *in;
    wifi_ap_config_t *out = &p->config.ap;
    clear_padding(out->ssid, n, out->password);
    out->ssid_len = n;
    out->channel = in->channel ? in->channel : 1;
    out->max_connection = in->max_connection ? in->max_connection : WMAC_DEFAULT_AP;
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    p->ap_default_limit = !in->max_connection;
#endif
    out->beacon_interval = in->beacon_interval ? in->beacon_interval : SOFTAP_BEACON_TU;
    out->dtim_period = in->dtim_period ? in->dtim_period : 1;
    memcpy(p->ssid, in->ssid, n);
    p->auth = in->authmode;
    bool pure = p->auth == WIFI_AUTH_WPA3_PSK;
    bool transition = p->auth == WIFI_AUTH_WPA2_WPA3_PSK;
    bool owe = p->auth == WIFI_AUTH_OWE;
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
    if (owe) {
        if (in->password[0] || in->sae_pwe_h2e != WPA3_SAE_PWE_UNSPECIFIED) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        out->pmf_cfg.required = true;
    }
#else
    if (owe) {
        return ESP_ERR_NOT_SUPPORTED;
    }
#endif
    out->pmf_cfg.capable = p->auth == WIFI_AUTH_WPA2_PSK || pure || transition || owe;
    if (pure || transition) {
        p->pwe = password_method(in->sae_pwe_h2e);
        if (!p->pwe) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!in->password[0] || strnlen((const char *)in->password, sizeof(in->password)) == 64) {
            return ESP_ERR_WIFI_PASSWORD;
        }
        out->pmf_cfg.required |= pure;
    }
    if (p->auth == WIFI_AUTH_OPEN) {
        if (in->password[0] || in->pairwise_cipher != WIFI_CIPHER_TYPE_NONE) {
            return ESP_ERR_WIFI_PASSWORD;
        }
    } else if (out->pmf_cfg.capable) {
        if (in->pairwise_cipher != WIFI_CIPHER_TYPE_NONE &&
            in->pairwise_cipher != WIFI_CIPHER_TYPE_CCMP) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        out->pairwise_cipher = WIFI_CIPHER_TYPE_CCMP;
        if (!pure && !owe && !profile_key(p->ssid, in->password, p->pmk)) {
            return ESP_ERR_WIFI_PASSWORD;
        }
    } else {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}
#endif

esp_err_t idf_profile_prepare(wifi_interface_t role, const wifi_config_t *input,
                              idf_profile_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    idf_profile_clear(out);
    if (!input) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t code;
    if (role == WIFI_IF_STA) {
        code = station(out, &input->sta);
    } else if (role == WIFI_IF_AP) {
#ifdef CONFIG_CEDARMAC_STA_ONLY
        return ESP_ERR_WIFI_MODE;
#else
        code = access_point(out, &input->ap);
#endif
    } else {
        return ESP_ERR_WIFI_IF;
    }
    if (code != ESP_OK) {
        idf_profile_clear(out);
    }
    return code;
}
