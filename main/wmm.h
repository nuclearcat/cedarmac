// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

// In order of service priority. These values differ from the on-air ACI.
typedef enum { WMM_BACKGROUND, WMM_BEST_EFFORT, WMM_VIDEO, WMM_VOICE } wmm_ac_t;
enum { WMM_PARAM_LEN = 26 };

size_t wmm_parameters(uint8_t out[WMM_PARAM_LEN]);
uint8_t wmm_tid(const uint8_t *ethernet, size_t len);
wmm_ac_t wmm_class(uint8_t tid);
uint32_t wmm_access(uint8_t tid, unsigned attempt, uint32_t random);
