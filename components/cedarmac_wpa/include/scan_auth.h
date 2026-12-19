// SPDX-License-Identifier: MIT
#pragma once

#include "personal.h"

typedef enum { SCAN_NONE, SCAN_TKIP, SCAN_CCMP, SCAN_TKIP_CCMP, SCAN_OTHER } scan_cipher_t;
typedef struct {
    bool wpa, psk, enterprise, sae, owe;
    scan_cipher_t pairwise, group;
} scan_auth_t;

// Parse advertised suites independently of which ones the station implements.
bool scan_auth(const personal_ies_t *security, scan_auth_t *out);
