// SPDX-License-Identifier: MIT
#pragma once

#include "cedarmac_mbo.h"
#include <stdbool.h>
#include <stddef.h>

enum {
    MBO_CHANNEL_MAX = 13, MBO_PROBE_LEN = 9, MBO_AP_LEN = 12,
    MBO_ASSOC_MAX = MBO_PROBE_LEN + 6 * MBO_CHANNEL_MAX,
    MBO_UPDATE_MAX = 4 + 10 * MBO_CHANNEL_MAX,
    MBO_TRANSITION_LEN = 9, MBO_NOTIFY = 26,
};

typedef struct {
    cedarmac_mbo_channels_t channels;
    unsigned revision;
    int64_t blocked_until_ms;
    uint8_t blocked_bssid[6];
} mbo_config_t;

typedef struct {
    mbo_config_t *config; // Radio task owns this across reconnects.
    bool capable;
    uint8_t token;
    unsigned reported;
} sta_mbo_t;

typedef struct {
    bool present, disallowed, retry;
    uint16_t delay;
} mbo_offer_t;

bool mbo_add(cedarmac_mbo_channels_t *channels, unsigned op, unsigned ch, unsigned pref, unsigned reason);
// All IE pointers below refer to complete elements, including ID and length.
bool mbo_ie(const uint8_t *ie);
bool mbo_offer(mbo_offer_t *out, const uint8_t *ie);
size_t mbo_ap(uint8_t *out, cedarmac_mbo_policy_t policy);
size_t mbo_station(uint8_t *out, const cedarmac_mbo_channels_t *channels);
bool mbo_association(cedarmac_mbo_peer_t *peer, const uint8_t *ie);
size_t mbo_notify(uint8_t *out, const cedarmac_mbo_channels_t *channels, uint8_t token);
bool mbo_update(cedarmac_mbo_peer_t *peer, const uint8_t *body, size_t len);
size_t mbo_transition(uint8_t *out, bool reject);
