// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "wmm.h"

// Single spatial stream. A zero MCS mask selects legacy rates and framing.
typedef struct {
    uint8_t mcs;
    wmm_edca_t edca[WMM_AC_COUNT];
    uint8_t secondary; // IEEE HT Operation offset, 1 above, 3 below, 0 for HT20
    bool short20, short40;
    uint8_t ampdu_params;
    uint8_t uapsd; // Trigger/delivery ACs offered, then accepted by both peers.
} ht_link_t;

enum { HT_CAP_LEN = 28, HT_REQUEST_LEN = HT_CAP_LEN + 9, HT_BSS_LEN = HT_CAP_LEN + 24 };
ht_link_t ht_parse(const uint8_t *ies, size_t len, uint8_t channel);
// Choose a secondary four channels away inside the permitted mask, or zero.
uint8_t ht_secondary(uint8_t primary, uint16_t channels);
size_t ht_bss(uint8_t out[HT_BSS_LEN], uint8_t channel, uint8_t secondary, bool mixed, bool narrow);
size_t ht_request(uint8_t out[HT_REQUEST_LEN], const ht_link_t *link);
uint8_t ht_center(uint8_t primary, uint8_t secondary);
uint8_t ht_phy_mode(uint8_t secondary);
