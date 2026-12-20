// SPDX-License-Identifier: MIT
#include "idf_nvs.h"
#include "nvs.h"
#include <stddef.h>
#include <string.h>

// Use a private namespace and a single versioned NVS blob. Store explicit
// octets, never SDK struct padding, session state or derived credentials.
static const char ns[] = "cedarmac", key[] = "wifi";
enum { FORMAT = 2, V1_SIZE = 227 };

typedef struct {
    uint8_t ssid[32], password[64], bssid[6];
    uint8_t channel, listen_lo, listen_hi, scan, sort, auth;
    int8_t rssi;
    uint8_t flags, pwe, pk;
} saved_sta_t;

enum {
    PIN = 1, PMF_REQUIRED = 2, RRM = 4, BTM = 8, FT = 16, NO_WPA3_COMPAT = 32, MBO = 64,
};

typedef struct {
    uint8_t ssid[32], password[64], channel, auth, hidden, limit, csa, required, pwe;
} saved_ap_t;

typedef struct {
    uint8_t version, mode, protocol[2], width[2];
    char cc[3];
    uint8_t first, count, policy;
    saved_sta_t sta;
    saved_ap_t ap;
    uint8_t retry, beacon_lo, beacon_hi, dtim, rekey_lo, rekey_hi;
} settings_t;

_Static_assert(offsetof(settings_t, retry) == V1_SIZE, "Keep the original NVS prefix");
_Static_assert(sizeof(settings_t) == V1_SIZE + 6, "Changing the NVS format requires a new version");

static void wipe(void *data, size_t len)
{
    volatile uint8_t *p = data;
    while (len--) {
        *p++ = 0;
    }
}

static void save_sta(saved_sta_t *s, const wifi_sta_config_t *c)
{
    *s = (saved_sta_t){
        .channel = c->channel, .listen_lo = c->listen_interval, .listen_hi = c->listen_interval >> 8,
        .scan = c->scan_method, .sort = c->sort_method, .auth = c->threshold.authmode,
        .rssi = c->threshold.rssi, .pwe = c->sae_pwe_h2e, .pk = c->sae_pk_mode,
        .flags = (c->bssid_set ? PIN : 0) | (c->pmf_cfg.required ? PMF_REQUIRED : 0) |
                 (c->rm_enabled ? RRM : 0) | (c->btm_enabled ? BTM : 0) |
                 (c->mbo_enabled ? MBO : 0) | (c->ft_enabled ? FT : 0) |
                 (c->disable_wpa3_compatible_mode ? NO_WPA3_COMPAT : 0),
    };
    memcpy(s->ssid, c->ssid, sizeof(s->ssid));
    memcpy(s->password, c->password, sizeof(s->password));
    if (c->bssid_set) {
        memcpy(s->bssid, c->bssid, sizeof(s->bssid));
    }
}

static void load_sta(wifi_sta_config_t *c, const saved_sta_t *s)
{
    c->channel = s->channel;
    c->listen_interval = s->listen_lo | (s->listen_hi << 8);
    c->scan_method = s->scan;
    c->sort_method = s->sort;
    c->threshold.authmode = s->auth;
    // OWE-only has a distinct threshold and always requires opt-in.
    c->owe_enabled = s->auth == WIFI_AUTH_OWE;
    c->threshold.rssi = s->rssi;
    c->sae_pwe_h2e = s->pwe;
    c->sae_pk_mode = s->pk;
    c->bssid_set = (s->flags & PIN) != 0;
    c->pmf_cfg.required = (s->flags & PMF_REQUIRED) != 0;
    c->rm_enabled = (s->flags & RRM) != 0;
    c->btm_enabled = (s->flags & BTM) != 0;
    c->mbo_enabled = (s->flags & MBO) != 0;
    c->ft_enabled = (s->flags & FT) != 0;
    c->disable_wpa3_compatible_mode = (s->flags & NO_WPA3_COMPAT) != 0;
    memcpy(c->ssid, s->ssid, sizeof(s->ssid));
    memcpy(c->password, s->password, sizeof(s->password));
    memcpy(c->bssid, s->bssid, sizeof(s->bssid));
}

#ifndef CONFIG_CEDARMAC_STA_ONLY
static void save_ap(saved_ap_t *s, const idf_profile_t *p)
{
    const wifi_ap_config_t *c = &p->config.ap;
    *s = (saved_ap_t){
        .channel = c->channel, .auth = c->authmode, .hidden = c->ssid_hidden,
        .limit = c->max_connection, .csa = c->csa_count,
        .required = c->pmf_cfg.required, .pwe = c->sae_pwe_h2e,
    };
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    // Recompute an implicit limit from this boot's key reservation.
    if (p->ap_default_limit) {
        s->limit = 0;
    }
#endif
    memcpy(s->ssid, c->ssid, sizeof(s->ssid));
    memcpy(s->password, c->password, sizeof(s->password));
}

static void load_ap(wifi_ap_config_t *c, const saved_ap_t *s)
{
    c->channel = s->channel;
    c->authmode = s->auth;
    c->ssid_hidden = s->hidden;
    c->max_connection = s->limit;
    c->csa_count = s->csa;
    c->pmf_cfg.required = s->required;
    c->sae_pwe_h2e = s->pwe;
    memcpy(c->ssid, s->ssid, sizeof(s->ssid));
    memcpy(c->password, s->password, sizeof(s->password));
}
#endif

static esp_err_t read_settings(nvs_handle_t handle, settings_t *s)
{
    size_t len = sizeof(*s);
    esp_err_t err = nvs_get_blob(handle, key, s, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *s = (settings_t){.version = FORMAT, .mode = idf_default_mode()};
        return ESP_OK;
    }
    if (err != ESP_OK || (len != V1_SIZE && len != sizeof(*s)) || s->mode > WIFI_MODE_APSTA) {
        return ESP_ERR_WIFI_NVS;
    }
    if (len == V1_SIZE && s->version == 1) {
        // Preserve v1's implicit hourly GTK rotation on protected APs.
        // Upgrade in RAM only, until a setter changes a saved value.
        s->version = FORMAT;
        s->retry = 0;
        s->beacon_lo = s->ap.ssid[0] ? 100 : 0;
        s->beacon_hi = 0;
        s->dtim = s->ap.ssid[0] ? 1 : 0;
        uint16_t rekey = s->ap.auth == WIFI_AUTH_OPEN ? 0 : 3600;
        s->rekey_lo = rekey;
        s->rekey_hi = rekey >> 8;
        return ESP_OK;
    }
    return len == sizeof(*s) && s->version == FORMAT ? ESP_OK : ESP_ERR_WIFI_NVS;
}

// Called only during init, before the radio starts. Rebuild the credentials
// through the same validators as esp_wifi_set_config(). Inactive profiles
// survive mode changes, and the station-only build leaves saved AP data alone.
static esp_err_t load_settings(const settings_t *s)
{
    if (s->first) {
        wifi_country_t local = {.schan = s->first, .nchan = s->count, .policy = s->policy};
        memcpy(local.cc, s->cc, sizeof(s->cc));
        if (!idf_country_config(&local, &idf.configured)) {
            return ESP_ERR_WIFI_NVS;
        }
    }
#ifndef CONFIG_CEDARMAC_STA_ONLY
    idf.mode = s->mode;
#endif
#ifdef CONFIG_CEDARMAC_IDF_AP_START_EVENTS
    idf.ap_explicit_20 = s->width[WIFI_IF_AP] == WIFI_BW20;
#endif
    for (unsigned i = 0; i < sizeof(idf.profiles) / sizeof(idf.profiles[0]); ++i) {
        // Never enable an HT feature omitted by a smaller firmware build.
        const unsigned legacy = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G;
        if (s->protocol[i] == legacy) {
            idf.protocol[i] = legacy;
        } else if (s->protocol[i] && s->protocol[i] != (legacy | WIFI_PROTOCOL_11N)) {
            return ESP_ERR_WIFI_NVS;
        }
        if (s->width[i] && s->width[i] != WIFI_BW20 && s->width[i] != WIFI_BW40) {
            return ESP_ERR_WIFI_NVS;
        }
#ifdef CONFIG_CEDARMAC_AP_HT40
        if (i == WIFI_IF_AP && s->width[i] == WIFI_BW40 && idf.mode == WIFI_MODE_AP &&
            (idf.protocol[i] & WIFI_PROTOCOL_11N) && idf_country_ht40(&idf.configured)) {
            idf.width[i] = WIFI_BW40;
        }
#endif
#ifdef CONFIG_CEDARMAC_HT40
        if (i == WIFI_IF_STA && s->width[i] == WIFI_BW40 && idf.mode == WIFI_MODE_STA &&
            (idf.protocol[i] & WIFI_PROTOCOL_11N) && idf_country_ht40(&idf.configured)) {
            idf.width[i] = WIFI_BW40;
        }
#endif
    }
    wifi_config_t cfg = {0};
    esp_err_t err = ESP_OK;
    if (s->sta.ssid[0]) {
        load_sta(&cfg.sta, &s->sta);
        cfg.sta.failure_retry_cnt = s->retry;
        err = idf_profile_prepare(WIFI_IF_STA, &cfg, &idf.profiles[WIFI_IF_STA]);
        wipe(&cfg, sizeof(cfg));
    }
#ifndef CONFIG_CEDARMAC_STA_ONLY
    if (err == ESP_OK && s->ap.ssid[0]) {
        load_ap(&cfg.ap, &s->ap);
        cfg.ap.beacon_interval = s->beacon_lo | (s->beacon_hi << 8);
        cfg.ap.dtim_period = s->dtim;
        cfg.ap.gtk_rekey_interval = s->rekey_lo | (s->rekey_hi << 8);
        err = idf_profile_prepare(WIFI_IF_AP, &cfg, &idf.profiles[WIFI_IF_AP]);
        wipe(&cfg, sizeof(cfg));
    }
#endif
    return err == ESP_OK ? ESP_OK : ESP_ERR_WIFI_NVS;
}

esp_err_t idf_nvs_load(void)
{
    nvs_handle_t handle;
    esp_err_t err = nvs_open(ns, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : ESP_ERR_WIFI_NVS;
    }
    settings_t saved;
    err = read_settings(handle, &saved);
    nvs_close(handle);
    if (err == ESP_OK) {
        err = load_settings(&saved);
    }
    wipe(&saved, sizeof(saved));
    return err;
}

// Merge *only* the current setter into flash. A RAM-only profile or an
// AP-learned country must never leak into a later, unrelated write.
static void update(settings_t *s, const idf_command_t *cmd)
{
    switch (cmd->op) {
    case IDF_SET_MODE:
        s->mode = cmd->value;
        if (s->mode == WIFI_MODE_AP || s->mode == WIFI_MODE_APSTA) {
            s->width[WIFI_IF_STA] = WIFI_BW20;
        }
        if (s->mode != WIFI_MODE_AP && s->width[WIFI_IF_AP] == WIFI_BW40) {
            // Zero means the default. Reserve BW20 for an explicit setting.
            s->width[WIFI_IF_AP] = 0;
        }
        break;
    case IDF_SET_PROTOCOL:
        s->protocol[cmd->role] = cmd->value;
        if (!(cmd->value & WIFI_PROTOCOL_11N) && s->width[cmd->role] == WIFI_BW40) {
            s->width[cmd->role] = 0;
        }
        break;
    case IDF_SET_WIDTH:
        s->width[cmd->role] = cmd->value;
        break;
    case IDF_SET_CONFIG: {
        const idf_profile_t *p = cmd->input;
        if (cmd->role == WIFI_IF_STA) {
            save_sta(&s->sta, &p->config.sta);
            s->retry = p->config.sta.failure_retry_cnt;
        }
#ifndef CONFIG_CEDARMAC_STA_ONLY
        else {
            save_ap(&s->ap, p);
            s->beacon_lo = p->config.ap.beacon_interval;
            s->beacon_hi = p->config.ap.beacon_interval >> 8;
            s->dtim = p->config.ap.dtim_period;
            s->rekey_lo = p->config.ap.gtk_rekey_interval;
            s->rekey_hi = p->config.ap.gtk_rekey_interval >> 8;
        }
#endif
        break;
    }
    case IDF_SET_COUNTRY: {
        const wifi_country_t *c = cmd->input;
        memcpy(s->cc, c->cc, sizeof(s->cc));
        s->first = c->schan;
        s->count = c->nchan;
        s->policy = c->policy;
        break;
    }
    default: break;
    }
}

esp_err_t idf_nvs_write(const idf_command_t *cmd)
{
    if (!idf.store_flash) {
        return ESP_OK;
    }
    nvs_handle_t handle;
    if (nvs_open(ns, NVS_READWRITE_PURGE, &handle) != ESP_OK) {
        return ESP_ERR_WIFI_NVS;
    }
    settings_t old;
    esp_err_t err = read_settings(handle, &old);
    if (err == ESP_OK) {
        settings_t next = old;
        update(&next, cmd);
        if (memcmp(&old, &next, sizeof(next))) {
            err = nvs_set_blob(handle, key, &next, sizeof(next));
            if (err == ESP_OK) {
                err = nvs_commit(handle);
            }
        }
        wipe(&next, sizeof(next));
    }
    wipe(&old, sizeof(old));
    nvs_close(handle);
    return err == ESP_OK ? ESP_OK : ESP_ERR_WIFI_NVS;
}

esp_err_t idf_nvs_erase(void)
{
    nvs_handle_t handle;
    if (nvs_open(ns, NVS_READWRITE_PURGE, &handle) != ESP_OK) {
        return ESP_ERR_WIFI_NVS;
    }
    esp_err_t err = nvs_erase_key(handle, key);
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;
    }
    nvs_close(handle);
    return err == ESP_OK ? ESP_OK : ESP_ERR_WIFI_NVS;
}
