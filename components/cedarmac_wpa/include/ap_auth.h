// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "personal.h"

typedef struct ap_auth ap_auth_t;
// One local controller can own two BSS identities with the same immutable
// WPA3 profile. No key material crosses the controller boundary.
typedef struct ap_ft_local ap_ft_local_t;
void ap_ft_local_clear(ap_ft_local_t **slot);
typedef bool (*ap_send_key_t)(void *ctx, unsigned aid, const uint8_t *data, size_t len,
                              bool encrypt);

// WPA2/WPA3-Personal or Enhanced Open with CCMP. The radio task owns the authenticator and
// calls personal_poll() for its timers. AID zero denotes group traffic.
typedef struct {
    const uint8_t *mac, *pmk, *domain, *password;
    ap_ft_local_t **ft_local;
    const char *ssid;
    cedar_pmf_t pmf;
    cedar_sae_pwe_t pwe;
    bool owe;
    uint8_t iface; // Hardware receiver bank for group and pairwise keys.
    uint16_t gtk_rekey_interval; // Seconds. Zero disables only periodic renewal.
} ap_auth_config_t;
ap_auth_t *ap_auth_create(const ap_auth_config_t *cfg, ap_send_key_t send, void *ctx);
void ap_auth_destroy(ap_auth_t *auth);
const uint8_t *ap_auth_ie(ap_auth_t *auth, size_t *len);
cedar_sae_t *ap_auth_sae_begin(ap_auth_t *auth, const uint8_t mac[6],
                               const uint8_t *ssid, size_t ssid_len, bool h2e);
// Stateless proof that a peer received our reply at this address. Valid
// for the lifetime of the AP.
enum { AP_SAE_TOKEN_LEN = 32 };
bool ap_auth_sae_token(ap_auth_t *auth, const uint8_t mac[6], uint8_t token[AP_SAE_TOKEN_LEN]);
enum { AP_FT_IE_SPACE = 384, AP_FT_REASSOC_TU = 1000 };
// Return an IEEE 802.11 status and complete reply IEs for FT authentication.
uint16_t ap_auth_ft(ap_auth_t *auth, unsigned aid, const uint8_t mac[6], unsigned channel,
                    const uint8_t *ies, size_t len, uint8_t out[AP_FT_IE_SPACE], size_t *used);
void ap_auth_cancel_ft(ap_auth_t *auth, unsigned aid);
typedef struct {
    const uint8_t *rsn, *rsnxe, *mdie, *ies, *owe_dh;
    const cedar_sae_keys_t *sae;
    bool h2e;
    size_t len;
    bool fast;
} ap_auth_request_t;
// IEEE 802.11 association status. A stale SAE session requires a fresh exchange.
uint16_t ap_auth_prepare(ap_auth_t *auth, unsigned aid, const uint8_t mac[6], unsigned channel,
                         const ap_auth_request_t *request);
bool ap_auth_assoc_ies(ap_auth_t *auth, unsigned aid, const uint8_t *request, size_t len,
                       bool reassoc, uint8_t *out, size_t *used);
bool ap_auth_start(ap_auth_t *auth, unsigned aid);
void ap_auth_input(ap_auth_t *auth, unsigned aid, const uint8_t *message, size_t len);
bool ap_auth_ready(ap_auth_t *auth, unsigned aid);
bool ap_auth_uses_ft(ap_auth_t *auth, unsigned aid);
bool ap_auth_uses_sae(ap_auth_t *auth, unsigned aid);
#ifdef CONFIG_CEDARMAC_AP_STATS
uint32_t ap_auth_group_generation(const ap_auth_t *auth);
#endif
bool ap_auth_uses_pmf(ap_auth_t *auth, unsigned aid);
size_t ap_auth_protect_mgmt(ap_auth_t *auth, unsigned aid, uint8_t *frame, size_t len,
                            size_t capacity);
const uint8_t *ap_auth_open_mgmt(ap_auth_t *auth, unsigned aid, const uint8_t *frame,
                                 size_t *len, size_t stripped);
bool ap_auth_failed(ap_auth_t *auth, unsigned aid);
void ap_auth_drop(ap_auth_t *auth, unsigned aid);
size_t ap_auth_encrypt(ap_auth_t *auth, unsigned aid, uint8_t *f, size_t len,
                       size_t capacity, uint8_t *slot);
// Check integrity before reordering. Commit the replay counter at delivery only.
const uint8_t *ap_auth_decrypt(ap_auth_t *auth, unsigned aid, const uint8_t *f,
                                size_t hdr, size_t *length, size_t stripped, bool commit);
