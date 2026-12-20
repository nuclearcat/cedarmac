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
#ifdef CONFIG_CEDARMAC_WDS
    bool ccmp_only;
#endif
    cedar_pmf_t pmf_policy;
    cedar_sae_pwe_t pwe;
    uint8_t password[63], password_len;
    cedar_pmksa_t *session;
    uint8_t pmk[32];
    personal_send_t send;
    void *ctx;
    int64_t last_mic_failure, blocked_until;

    struct wpa_sm *sm;
    cedar_sae_t *exchange;
    cedar_sae_keys_t pending_sae;
    int64_t resume_until;
    bool sae, h2e, confirming;
    uint8_t next_group;
    uint8_t ap[6];
    enum wpa_states state;
    bool failed, ft, transitioning, pmf;
    int pairwise, group;
    uint8_t assoc_ie[384];
    size_t ie_len;
    struct temporal_key ptk, gtk[WMAC_GROUP_KEYS];
    struct integrity_key igtk[2];
    struct cipher_buffer work;
};
