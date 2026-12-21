// SPDX-License-Identifier: MIT
// Exercise the Wi-Fi worker with controlled NVS errors. The separate
// nvs_boot firmware uses the actual ESP-IDF NVS implementation in QEMU.
#define _GNU_SOURCE
#include "idf_driver.h"
#include "nvs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define call(code, ...) idf_dispatch(&(idf_command_t){.op = (code), __VA_ARGS__})

typedef struct {
    size_t len;
    uint8_t data[512];
} blob_t;

static blob_t saved, pending;
static unsigned opens, writes, commits;
static bool active;
static enum { OK, OPEN, READ, WRITE, COMMIT, ERASE } fail;

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *handle)
{
    assert(!active && !strcmp(ns, "cedarmac"));
    ++opens;
    if (fail == OPEN) {
        return ESP_ERR_NVS_NOT_INITIALIZED;
    }
    if (!saved.len && mode == NVS_READONLY) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    active = true;
    pending = saved;
    assert(mode == NVS_READONLY || mode == NVS_READWRITE_PURGE);
    *handle = mode == NVS_READWRITE_PURGE ? 2 : 1;
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    assert(active && h && !strcmp(key, "wifi"));
    if (fail == READ) {
        return ESP_FAIL;
    }
    if (!saved.len) {
        return ESP_ERR_NVS_NOT_FOUND;
    }
    if (*len < saved.len) {
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    *len = saved.len;
    memcpy(out, saved.data, *len);
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *data, size_t len)
{
    assert(active && h == 2 && !strcmp(key, "wifi") && len <= sizeof(pending.data));
    ++writes;
    if (fail == WRITE) {
        return ESP_ERR_NVS_NOT_ENOUGH_SPACE;
    }
    pending.len = len;
    memcpy(pending.data, data, len);
    return ESP_OK;
}

esp_err_t nvs_erase_key(nvs_handle_t h, const char *key)
{
    assert(active && h == 2 && !strcmp(key, "wifi"));
    if (fail == ERASE) {
        return ESP_FAIL;
    }
    pending.len = 0;
    return saved.len ? ESP_OK : ESP_ERR_NVS_NOT_FOUND;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    assert(active && h == 2);
    if (fail == COMMIT) {
        return ESP_FAIL;
    }
    ++commits;
    saved = pending;
    return ESP_OK;
}

void nvs_close(nvs_handle_t h)
{
    assert(active && h);
    active = false;
}

static esp_err_t configure(wifi_interface_t role, const wifi_config_t *cfg)
{
    idf_profile_t p;
    assert(idf_profile_prepare(role, cfg, &p) == ESP_OK);
    // Neither the derived key nor the session cache belongs in NVS.
    memset(p.pmk, 0xa9, sizeof(p.pmk));
    memset(&p.session, 0xa9, sizeof(p.session));
    return call(IDF_SET_CONFIG, .role = role, .input = &p, .profile_generation = idf_profile_generation());
}

void idf_nvs_test(void)
{
    wifi_init_config_t init = {.nvs_enable = 1, .espnow_max_encrypt_num = 8};
    wifi_config_t sta = {.sta = {
        .ssid = "station", .password = "test-only", .listen_interval = 65535, .channel = 6,
        .threshold = {.rssi = -73, .authmode = WIFI_AUTH_WPA2_PSK}, .pmf_cfg.required = true,
        .sort_method = WIFI_CONNECT_AP_BY_SECURITY, .failure_retry_cnt = 255,
#ifdef CONFIG_CEDARMAC_MBO
        .mbo_enabled = true,
#endif
        .scan_method = WIFI_ALL_CHANNEL_SCAN, .rm_enabled = true, .btm_enabled = true, .ft_enabled = true,
    }};
    wifi_config_t ap = {.ap = {
        .ssid = "access-point", .password = "test-only", .authmode = WIFI_AUTH_WPA3_PSK,
        .beacon_interval = 1100, .dtim_period = 3, .gtk_rekey_interval = 7200,
        .channel = 11, .ssid_hidden = 1, .csa_count = 6, .sae_pwe_h2e = WPA3_SAE_PWE_HASH_TO_ELEMENT,
    }};
    wifi_config_t temp = {.sta.ssid = "temporary"};
    assert(!opens && !active); // Earlier dispatcher tests ran with NVS disabled.
    fail = OPEN;
    assert(call(IDF_INIT, .input = &init) == ESP_ERR_WIFI_NVS);
    fail = OK;
    assert(call(IDF_INIT, .input = &init) == ESP_OK && !writes);
    assert(call(IDF_STORAGE, .value = -1) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "US", .value = false) == ESP_OK);
    assert(call(IDF_SET_WIDTH, .value = WIFI_BW40) == ESP_OK);
    assert(call(IDF_DEINIT) == ESP_OK && call(IDF_INIT, .input = &init) == ESP_OK);
    assert(idf_bandwidth(WIFI_IF_STA) == WIFI_BW40 && !memcmp(idf.country.cc, "US", 2));
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(call(IDF_SET_PROTOCOL, .role = WIFI_IF_AP, .value = WIFI_PROTOCOL_11B | WIFI_PROTOCOL_11G) == ESP_OK);
    memcpy(sta.sta.password + 20, "unused", 6);
    memcpy(sta.sta.bssid, "unused", 6);
    assert(configure(WIFI_IF_STA, &sta) == ESP_OK && configure(WIFI_IF_AP, &ap) == ESP_OK);
    unsigned count = commits;
    assert(configure(WIFI_IF_STA, &sta) == ESP_OK && configure(WIFI_IF_AP, &ap) == ESP_OK);
    assert(!active && writes == count && commits == count);
    assert(!memmem(saved.data, saved.len, "unused", 6));
    assert(!memmem(saved.data, saved.len, "\xa9\xa9\xa9\xa9", 4));
    assert(idf.profiles[1].config.ap.max_connection == 2);
    assert(call(IDF_DEINIT) == ESP_OK);
    init.espnow_max_encrypt_num = 6;
    assert(call(IDF_INIT, .input = &init) == ESP_OK && idf.mode == WIFI_MODE_APSTA);
    assert(idf_bandwidth(WIFI_IF_STA) == WIFI_BW20 && !(idf.protocol[1] & WIFI_PROTOCOL_11N));
    wifi_sta_config_t *s = &idf.profiles[0].config.sta;
    wifi_ap_config_t *a = &idf.profiles[1].config.ap;
    assert(s->failure_retry_cnt == 255 && s->sort_method == WIFI_CONNECT_AP_BY_SECURITY);
    assert(s->listen_interval == 65535 && s->threshold.rssi == -73 && s->pmf_cfg.required);
    assert(s->mbo_enabled == sta.sta.mbo_enabled);
    assert(s->rm_enabled && s->btm_enabled && s->ft_enabled && s->scan_method == WIFI_ALL_CHANNEL_SCAN);
    idf_profile_t expected;
    assert(idf_profile_prepare(WIFI_IF_STA, &sta, &expected) == ESP_OK);
    assert(!memcmp(expected.pmk, idf.profiles[0].pmk, sizeof(expected.pmk)));
    idf_profile_clear(&expected);
    assert(a->beacon_interval == 1100 && a->dtim_period == 3 && a->gtk_rekey_interval == 7200);
    assert(a->max_connection == 4 && a->ssid_hidden && a->csa_count == 6 && a->pmf_cfg.required);
    assert(a->sae_pwe_h2e == WPA3_SAE_PWE_HASH_TO_ELEMENT && idf.profiles[1].auth == WIFI_AUTH_WPA3_PSK);
    assert(commits == count && !active);
    puts("PASS  NVS restores both profiles, HT settings and local policy without persisting runtime state");

    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_RAM) == ESP_OK);
    unsigned generation = idf_profile_generation(), before = opens;
    assert(configure(WIFI_IF_STA, &temp) == ESP_OK && opens == before);
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_FLASH) == ESP_OK);
    assert(call(IDF_SET_CONFIG, .profile_generation = generation) == ESP_ERR_WIFI_STATE);
    assert(call(IDF_SET_COUNTRY_CODE, .input = "DE") == ESP_OK);
    assert(!memmem(saved.data, saved.len, "temporary", 9));
    assert(!strcmp(idf.profiles[0].ssid, "temporary"));
    assert(call(IDF_DEINIT) == ESP_OK && call(IDF_INIT, .input = &init) == ESP_OK);
    assert(!strcmp(idf.profiles[0].ssid, "station") && !memcmp(idf.country.cc, "DE", 2));
    puts("PASS  RAM-to-flash changes isolate temporary credentials and invalidate outstanding submissions");

    assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(call(IDF_START) == ESP_OK && idf.home == 1);
    for (fail = OPEN; fail <= COMMIT; ++fail) {
        assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_ERR_WIFI_NVS);
        assert(!active && idf.started && idf.mode == WIFI_MODE_STA && idf.home == 1 && idf.current == 1);
    }
    fail = OK;
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK && idf.home == 11);
    assert(call(IDF_STOP) == ESP_OK);
    puts("PASS  NVS failure preserves the running station and restores the original channel");

    for (fail = OPEN; fail <= COMMIT; ++fail) {
        assert(configure(WIFI_IF_STA, &temp) == ESP_ERR_WIFI_NVS);
        assert(call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_ERR_WIFI_NVS);
        assert(call(IDF_SET_COUNTRY_CODE, .input = "US") == ESP_ERR_WIFI_NVS);
        assert(!active && !strcmp(idf.profiles[0].ssid, "station") && idf.mode == WIFI_MODE_APSTA);
        assert(!memcmp(idf.country.cc, "DE", 2));
    }
    assert(call(IDF_RESTORE) == ESP_ERR_WIFI_NVS && idf.mode == WIFI_MODE_APSTA);
    assert(call(IDF_DEINIT) == ESP_OK);
    fail = OK;
    blob_t good = saved;
    assert(good.len == 233 && good.data[0] == 2);
    saved.len = 227;
    saved.data[0] = 1;
    assert(call(IDF_INIT, .input = &init) == ESP_OK);
    assert(a->beacon_interval == 100 && a->dtim_period == 1 && a->gtk_rekey_interval == 3600);
    assert(saved.len == 227 && !s->failure_retry_cnt);
    assert(configure(WIFI_IF_AP, &ap) == ESP_OK && saved.len == 233 && saved.data[0] == 2);
    assert(call(IDF_DEINIT) == ESP_OK);
    saved = good;
    puts("PASS  NVS v1 settings preserve hourly rotation until a v2 profile change");
    saved.data[0]++;
    assert(call(IDF_INIT, .input = &init) == ESP_ERR_WIFI_NVS && !active);
    saved = good;
    saved.len--;
    assert(call(IDF_INIT, .input = &init) == ESP_ERR_WIFI_NVS && !active);
    saved = good;
    assert(call(IDF_INIT, .input = &init) == ESP_OK);
    assert(call(IDF_STORAGE, .value = WIFI_STORAGE_RAM) == ESP_OK);
    assert(call(IDF_RESTORE) == ESP_OK && !saved.len && !idf.profiles[0].ssid[0]);
    assert(configure(WIFI_IF_STA, &temp) == ESP_OK && !saved.len);
    assert(call(IDF_RESTORE) == ESP_OK && call(IDF_DEINIT) == ESP_OK && !active);
    puts("PASS  Failed NVS operations preserve active settings, reject invalid records and release handles");

    // The API permits a full-width SSID and a 64-hex PSK without terminators.
    wifi_config_t full = {.sta = {
        .bssid_set = true, .bssid = {2, 0, 1, 2, 3, 4}, .threshold.authmode = WIFI_AUTH_WPA2_PSK,
        .scan_method = WIFI_FAST_SCAN, .failure_retry_cnt = 255,
    }};
    memset(full.sta.ssid, 's', sizeof(full.sta.ssid));
    memset(full.sta.password, 'b', sizeof(full.sta.password));
    assert(call(IDF_INIT, .input = &init) == ESP_OK);
    assert(configure(WIFI_IF_STA, &full) == ESP_OK);
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_NULL) == ESP_OK);
    assert(call(IDF_DEINIT) == ESP_OK && call(IDF_INIT, .input = &init) == ESP_OK);
    assert(idf.mode == WIFI_MODE_NULL && call(IDF_SET_MODE, .value = WIFI_MODE_STA) == ESP_OK);
    assert(!memcmp(s->ssid, full.sta.ssid, 32) && !memcmp(s->password, full.sta.password, 64));
    assert(s->bssid_set && !memcmp(s->bssid, full.sta.bssid, 6) && idf.profiles[0].pmk[31] == 0xbb);
    assert(s->scan_method == WIFI_FAST_SCAN && s->failure_retry_cnt == 255);
    assert(call(IDF_RESTORE) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  NVS restores fast scan, retry count, pinned BSSID, 32-byte SSID and full-length PSK in an inactive role");

    wifi_config_t owe = {.sta = {.ssid = "enhanced", .owe_enabled = true,
                                .threshold.authmode = WIFI_AUTH_OWE}};
    assert(call(IDF_INIT, .input = &init) == ESP_OK);
    wifi_config_t owe_ap = {.ap = {.ssid = "enhanced-ap", .authmode = WIFI_AUTH_OWE}};
    assert(call(IDF_SET_MODE, .value = WIFI_MODE_APSTA) == ESP_OK);
    assert(configure(WIFI_IF_STA, &owe) == ESP_OK && configure(WIFI_IF_AP, &owe_ap) == ESP_OK);
    assert(call(IDF_DEINIT) == ESP_OK && call(IDF_INIT, .input = &init) == ESP_OK);
    assert(s->owe_enabled && s->threshold.authmode == WIFI_AUTH_OWE && !s->password[0]);
    assert(idf.profiles[0].auth == WIFI_AUTH_OWE && s->pmf_cfg.required);
    assert(a->authmode == WIFI_AUTH_OWE && a->pmf_cfg.required && !a->password[0]);
    assert(idf.profiles[1].auth == WIFI_AUTH_OWE && a->pairwise_cipher == WIFI_CIPHER_TYPE_CCMP);
    assert(call(IDF_DISABLE_PMF) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_DISABLE_PMF, .role = WIFI_IF_AP) == ESP_ERR_INVALID_ARG);
    assert(call(IDF_RESTORE) == ESP_OK && call(IDF_DEINIT) == ESP_OK);
    puts("PASS  NVS restores mandatory management frame protection for both Enhanced Open roles");
}
