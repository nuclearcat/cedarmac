// SPDX-License-Identifier: MIT
#pragma once

#include "esp_now.h"

typedef esp_err_t (*test_tune_t)(uint8_t channel);
void now_test_endpoint(const char *name, const uint8_t local[6], unsigned channel,
                       wifi_interface_t iface, test_tune_t tune);

#ifdef CEDARMAC_NOW_CHECKS
esp_err_t now_test_check(char op, const uint8_t *peer, esp_now_send_cb_t restore);
#endif
