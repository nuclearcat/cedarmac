// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The two low bits select the permitted password element derivations.
typedef enum {
    CEDAR_SAE_OFF,
    CEDAR_SAE_HUNT = 1,
    CEDAR_SAE_H2E = 2,
    CEDAR_SAE_BOTH = CEDAR_SAE_HUNT | CEDAR_SAE_H2E,
} cedar_sae_pwe_t;

enum {
    CEDAR_SAE_GROUP = 19,
    CEDAR_SAE_LIFETIME_S = 3600,
    CEDAR_SAE_TOKEN = 76,
    CEDAR_SAE_HASH = 126,
    CEDAR_SAE_COMMIT_LEN = 98, // Group 19, no password identifier or rejected groups.
    CEDAR_SAE_CONFIRM_LEN = 34,
    CEDAR_SAE_MAX_BODY = 6 + CEDAR_SAE_COMMIT_LEN + 3 + 254,
};

typedef struct cedar_sae cedar_sae_t;
typedef struct {
    uint8_t pmk[32], pmkid[16];
} cedar_sae_keys_t;

// Owned by a single station profile. No traffic keys survive disconnect.
typedef struct {
    int64_t expires;
    cedar_sae_keys_t keys;
    uint8_t local[6], ap[6], ssid[32], ssid_len;
    bool h2e;
} cedar_pmksa_t;
void cedar_pmksa_clear(cedar_pmksa_t *session);

// One association attempt owns one exchange. Never reuse one for a new peer.
cedar_sae_t *cedar_sae_start(const uint8_t local[6], const uint8_t peer[6],
                             const uint8_t *ssid, size_t ssid_len,
                             const uint8_t *password, size_t password_len, bool h2e);
void cedar_sae_destroy(cedar_sae_t *s);
// Write the complete authentication body. Retries keep the original commit.
size_t cedar_sae_write(const cedar_sae_t *s, unsigned seq, uint8_t *body, size_t capacity);
// Input to each method starts after the three fixed authentication fields.
bool cedar_sae_token(cedar_sae_t *s, const uint8_t *payload, size_t len);
bool cedar_sae_commit(cedar_sae_t *s, const uint8_t *payload, size_t len);
bool cedar_sae_confirm(cedar_sae_t *s, const uint8_t *payload, size_t len);
const cedar_sae_keys_t *cedar_sae_keys(const cedar_sae_t *s);
