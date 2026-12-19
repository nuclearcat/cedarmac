// SPDX-License-Identifier: MIT
#pragma once

#include "esp_wifi.h"

// Country codes are three octets, with no trailing NUL.
bool idf_country_code(const char *code, bool automatic, wifi_country_t *out);
bool idf_country_config(const wifi_country_t *input, wifi_country_t *out);
bool idf_country_ht40(const wifi_country_t *country);
uint16_t idf_country_channels(const wifi_country_t *country);
wifi_country_t idf_country_effective(const wifi_country_t *local, const wifi_country_t *ap);
bool idf_country_record(const uint8_t *body, size_t len, uint8_t primary, wifi_country_t *out);
