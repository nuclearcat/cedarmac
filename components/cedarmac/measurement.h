// SPDX-License-Identifier: MIT
#pragma once

#include "cedarmac_measurement.h"
#include <stdbool.h>
#include <stddef.h>

enum {
    RM_LINK = 1, RM_PASSIVE = 16, RM_TABLE = 64,
    RM_REQUEST_MAX = 26, RM_REPORT_MAX = 34,
    RM_MAX_DURATION_TU = 1000,
};

// A single immediate measurement per dialog. The action category and
// code are included. The caller authenticates both endpoints first.
typedef struct {
    cedarmac_measure_type_t type;
    uint8_t dialog, token;
    uint16_t duration_tu;
    uint8_t reject;
} measurement_request_t;

size_t measurement_request(uint8_t out[RM_REQUEST_MAX], const measurement_request_t *req,
                           const uint8_t bssid[6], unsigned channel, int8_t power_dbm);
bool measurement_parse(measurement_request_t *req, const uint8_t *body, size_t len,
                       const uint8_t bssid[6], unsigned channel, const uint8_t *ssid, size_t size);
size_t measurement_reply(uint8_t out[RM_REPORT_MAX], const measurement_request_t *req,
                         const cedarmac_measurement_t *sample);
bool measurement_result(cedarmac_measurement_t *result, const uint8_t *body, size_t len,
                        const uint8_t bssid[6], unsigned channel);
uint8_t measurement_rcpi(int8_t rssi);
