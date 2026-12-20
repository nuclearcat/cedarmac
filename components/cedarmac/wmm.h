// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// In order of service priority. These values differ from the on-air ACI.
typedef enum { WMM_BACKGROUND, WMM_BEST_EFFORT, WMM_VIDEO, WMM_VOICE, WMM_AC_COUNT } wmm_ac_t;
typedef struct {
    // A zero AIFSN disables this class. CW values are exponents.
    uint8_t aifsn, cw_min, cw_max;
} wmm_edca_t;
enum { WMM_PARAM_LEN = 26 };

// WMM QoS Info uses a different bit order from both ACI and scheduler priority.
enum {
    WMM_UAPSD_VO = 1, WMM_UAPSD_VI = 2, WMM_UAPSD_BK = 4, WMM_UAPSD_BE = 8,
    WMM_UAPSD_ALL = 15, WMM_SP_TWO = 0x20, WMM_AP_UAPSD = 0x80, WMM_EOSP = 0x10,
};
size_t wmm_parameters(uint8_t out[WMM_PARAM_LEN], bool uapsd);
uint8_t wmm_uapsd_bit(uint8_t tid);
uint8_t wmm_trigger_tid(uint8_t mask);
uint8_t wmm_tid(const uint8_t *ethernet, size_t len);
wmm_ac_t wmm_class(uint8_t tid);
uint8_t wmm_uplink(const wmm_edca_t *edca, const uint8_t *ethernet, size_t len);
uint32_t wmm_access(uint8_t tid, unsigned attempt, uint32_t random);
