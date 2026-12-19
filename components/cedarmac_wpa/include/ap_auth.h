// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ap_auth ap_auth_t;
typedef bool (*ap_send_key_t)(void *ctx, unsigned aid, const uint8_t *data, size_t len,
                              bool encrypt);

// WPA2-Personal with CCMP only. The radio task owns the authenticator and
// calls personal_poll() for its timers. AID zero denotes group traffic.
ap_auth_t *ap_auth_create(const uint8_t mac[6], const uint8_t pmk[32], const char *ssid,
                          const uint8_t *domain, ap_send_key_t send, void *ctx);
void ap_auth_destroy(ap_auth_t *auth);
const uint8_t *ap_auth_ie(ap_auth_t *auth, size_t *len);
enum { AP_FT_IE_SPACE = 384, AP_FT_REASSOC_TU = 1000 };
// Return an IEEE 802.11 status and complete reply IEs for FT authentication.
uint16_t ap_auth_ft(ap_auth_t *auth, unsigned aid, const uint8_t mac[6],
                    const uint8_t *ies, size_t len, uint8_t out[AP_FT_IE_SPACE], size_t *used);
void ap_auth_cancel_ft(ap_auth_t *auth, unsigned aid);
typedef struct {
    const uint8_t *rsn, *mdie, *ies;
    size_t len;
    bool fast;
} ap_auth_request_t;
bool ap_auth_prepare(ap_auth_t *auth, unsigned aid, const uint8_t mac[6], unsigned channel,
                     const ap_auth_request_t *request);
bool ap_auth_assoc_ies(ap_auth_t *auth, unsigned aid, const uint8_t *request, size_t len,
                       bool reassoc, uint8_t *out, size_t *used);
bool ap_auth_start(ap_auth_t *auth, unsigned aid);
void ap_auth_input(ap_auth_t *auth, unsigned aid, const uint8_t *message, size_t len);
bool ap_auth_ready(ap_auth_t *auth, unsigned aid);
bool ap_auth_uses_ft(ap_auth_t *auth, unsigned aid);
bool ap_auth_failed(ap_auth_t *auth, unsigned aid);
void ap_auth_drop(ap_auth_t *auth, unsigned aid);
size_t ap_auth_encrypt(ap_auth_t *auth, unsigned aid, uint8_t *f, size_t len,
                       size_t capacity, uint8_t *slot);
const uint8_t *ap_auth_decrypt(ap_auth_t *auth, unsigned aid, const uint8_t *f,
                                size_t hdr, size_t *length, size_t stripped);
