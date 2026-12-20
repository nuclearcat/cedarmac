// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

struct wpa_authenticator;
struct wpa_state_machine;

// One generated RSNE and group 19 DH element. Replay the same response
// across association retries, without keeping the temporary ECDH context.
typedef struct {
    uint8_t len;
    uint8_t ies[128];
} ap_owe_reply_t;

uint16_t ap_owe_prepare(struct wpa_authenticator *auth, struct wpa_state_machine *sm,
                        const uint8_t mac[6], unsigned channel, const uint8_t *rsn,
                        const uint8_t *dh, uint8_t pmk[32], ap_owe_reply_t *reply);
