// SPDX-License-Identifier: MIT
#pragma once

#include "cedarmac_wds.h"
#include <stdbool.h>

bool wds_contains(const cedarmac_wds_config_t *cfg, const uint8_t *mac);
bool wds_valid(const cedarmac_wds_config_t *cfg, const uint8_t *station);
bool wds_forwardable(const uint8_t *dest, unsigned type);
bool wds_uplink(const cedarmac_wds_config_t *cfg, const uint8_t *station, const uint8_t *ap,
                const uint8_t *frame, size_t len);

enum { WDS_LOCAL = 1, WDS_WIRED = 2 };
unsigned wds_route(const cedarmac_wds_config_t *cfg, const uint8_t *station, bool four,
                   const uint8_t *dest, const uint8_t *src, unsigned protocol);

bool wds_ap_valid(const cedarmac_ap_wds_config_t *cfg, const uint8_t *ap);
// Resolve the bridge itself as well as the Ethernet addresses behind it.
const uint8_t *wds_ap_station(const cedarmac_ap_wds_config_t *cfg, const uint8_t *addr);
