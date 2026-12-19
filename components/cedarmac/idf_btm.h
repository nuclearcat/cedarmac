// SPDX-License-Identifier: MIT
#pragma once
#include "idf_scan.h"

typedef struct {
    unsigned reason;
    bool include_scan;
    neighbor_list_t candidates;
} idf_btm_query_t;

// Parse the ESP-IDF "neighbor=..." argument on the API caller's task.
// Merge unconsumed, recent matching scan records only on the radio task.
bool idf_btm_parse(neighbor_list_t *out, const char *input);
void idf_btm_append(neighbor_list_t *list, const idf_scan_t *scan, const wifi_ap_record_t *home);
