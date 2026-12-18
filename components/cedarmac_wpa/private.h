// SPDX-License-Identifier: MIT
#pragma once
#include "includes.h"
#include "common.h"
#include "rsn_supp/wpa.h"
#include "personal.h"
#include "wmac.h"

enum { MAX_LLC = 1508 };
struct temporal_key {
    enum wpa_alg alg;
    uint8_t material[32];
    uint64_t tx_pn, rx_pn[17];
};

struct personal {
    personal_mode_t mode;
    uint8_t pmk[32];
    personal_send_t send;
    void *ctx;
    int64_t last_mic_failure, blocked_until;

    struct wpa_sm *sm;
    uint8_t ap[6];
    enum wpa_states state;
    bool failed;
    int pairwise, group;
    uint8_t assoc_ie[80];
    size_t ie_len;
    struct temporal_key ptk, gtk[WMAC_GROUP_KEYS];
    // Upstream aes-ccm uses aligned, distinct input/output and may write a
    // complete last AES block to the output even for a partial final block.
    _Alignas(4) uint8_t plain[CEDARMAC_MAX_AMSDU + 16];
    _Alignas(4) uint8_t crypt[CEDARMAC_MAX_AMSDU + 16];
};
