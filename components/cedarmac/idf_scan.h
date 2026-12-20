// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"
#include "station.h"
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
#include "cedarmac_scan.h"
#endif

enum { IDF_SCAN_LIMIT = 32 };

typedef struct {
    uint8_t ssid[33], bssid[6];
    bool by_bssid, show_hidden, active;
    uint16_t channels;
    wifi_scan_time_t time;
    uint8_t home_ms, capacity;
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
    char names[CEDARMAC_SCAN_MAX_SSIDS][STA_MAX_SSID + 1];
    uint8_t count, probes; // bit zero for wildcard, remaining bits for directed probes
#endif
} idf_scan_plan_t;

typedef struct {
    idf_scan_plan_t plan;
    wifi_ap_record_t *list;
    unsigned count;
} idf_scan_t;

esp_err_t idf_scan_defaults(const wifi_scan_default_params_t *input,
                            wifi_scan_default_params_t *out);
esp_err_t idf_scan_plan(const wifi_scan_default_params_t *defaults,
                        const wifi_scan_config_t *input, idf_scan_plan_t *plan);
esp_err_t idf_scan_begin(idf_scan_t *scan, const idf_scan_plan_t *plan);
#ifdef CONFIG_CEDARMAC_MULTI_SCAN
esp_err_t idf_scan_targets(idf_scan_plan_t *plan, const cedarmac_scan_ssid_t *targets, size_t count);
uint8_t idf_scan_probe_bit(const idf_scan_plan_t *plan, const uint8_t *ssid);
#endif
bool idf_scan_record(const station_t *sta, const uint8_t *frame, size_t n, int8_t rssi,
                     wifi_ap_record_t *out);
void idf_scan_add(idf_scan_t *scan, const wifi_ap_record_t *record);
esp_err_t idf_scan_fetch(idf_scan_t *scan, wifi_ap_record_t *out, uint16_t *count);
void idf_scan_clear(idf_scan_t *scan);
