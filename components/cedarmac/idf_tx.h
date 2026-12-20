// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"

enum { IDF_RAW_MAX = 1500 };

typedef struct {
    const uint8_t *bytes;
    int len;
    bool system_sequence;
} idf_frame_t;

typedef struct {
    wifi_interface_t role;
    wifi_phy_rate_t rate;
    idf_frame_t frame;
    bool no_ack;
} idf_tx_t;

esp_err_t idf_tx_config(wifi_interface_t role, const wifi_tx_rate_config_t *cfg, bool rate_only);
esp_err_t idf_tx_submit(wifi_interface_t role, const idf_frame_t *frame, const uint8_t *bssid);
esp_err_t idf_tx_action(wifi_interface_t role, const uint8_t *frame, int length, bool no_ack);
void idf_tx_complete(wifi_interface_t role, wifi_phy_rate_t rate, uint8_t *frame,
                     size_t length, bool success);
esp_err_t idf_radio_send(const idf_tx_t *request);
