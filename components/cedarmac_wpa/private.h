// SPDX-License-Identifier: MIT
#pragma once
#include "includes.h"
#include "common.h"
#include "rsn_supp/wpa.h"
#include "personal.h"
#include "wmac.h"
#include "frame_cipher.h"

struct personal {
    personal_mode_t mode;
    bool allow_ft;
    uint8_t pmk[32];
    personal_send_t send;
    void *ctx;
    int64_t last_mic_failure, blocked_until;

    struct wpa_sm *sm;
    uint8_t next_group;
    uint8_t ap[6];
    enum wpa_states state;
    bool failed, ft, transitioning;
    int pairwise, group;
    uint8_t assoc_ie[384];
    size_t ie_len;
    struct temporal_key ptk, gtk[WMAC_GROUP_KEYS];
    struct cipher_buffer work;
};
