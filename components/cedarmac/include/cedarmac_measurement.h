// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

typedef enum {
    CEDARMAC_MEASURE_LINK = 1,
    CEDARMAC_MEASURE_TABLE,     // Latest beacon of the current BSS
    CEDARMAC_MEASURE_PASSIVE,   // Listen on the associated channel
} cedarmac_measure_type_t;

typedef enum {
    CEDARMAC_MEASURE_PENDING,
    CEDARMAC_MEASURE_READY,
    CEDARMAC_MEASURE_EMPTY,
    CEDARMAC_MEASURE_REFUSED,
    CEDARMAC_MEASURE_INCAPABLE,
    CEDARMAC_MEASURE_TIMEOUT,
} cedarmac_measure_status_t;

typedef struct {
    cedarmac_measure_type_t type;
    cedarmac_measure_status_t status;
    uint8_t token;
    uint8_t rcpi, rsni; // RCPI / 2 - 110 gives dBm. 255 means unavailable.
    int8_t tx_power_dbm, margin_db; // Link report only
    uint8_t bssid[6], channel, phy; // Beacon report only
    uint16_t duration_tu;
    uint64_t start_tsf;
    uint32_t parent_tsf;
} cedarmac_measurement_t;
