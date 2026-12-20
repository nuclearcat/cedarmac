// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "pmf.h"
#include "sae_exchange.h"

typedef enum { PERSONAL_WPA2, PERSONAL_WPA, PERSONAL_WPA3, PERSONAL_OWE } personal_mode_t;
enum { CEDARMAC_MAX_AMSDU = 3839 };
typedef struct personal personal_t;
typedef bool (*personal_send_t)(void *ctx, const uint8_t *eapol, size_t length);

// Each non-NULL element includes its ID, checked length byte and complete value.
typedef struct {
    const uint8_t *wpa, *rsn, *rsnxe, *mdie;
    bool h2e_only;
} personal_ies_t;

personal_t *personal_create(personal_mode_t mode, const uint8_t pmk[32], bool allow_ft,
                            personal_send_t send, void *ctx);
void personal_reset(personal_t *p);
bool personal_set_pmf(personal_t *p, cedar_pmf_t policy);
// A passphrase enables SAE on a transition network. PERSONAL_WPA3
// additionally requires it on every selected BSS. The optional session
// must be cleared when replacing the profile, even for the same SSID.
bool personal_set_sae(personal_t *p, cedar_sae_pwe_t pwe, const uint8_t *password, size_t len,
                      cedar_pmksa_t *session);
void personal_save_sae(personal_t *p, const uint8_t mac[6], const uint8_t *ssid, size_t ssid_len);
bool personal_retry_sae(personal_t *p, const uint8_t mac[6], const uint8_t *ssid, size_t ssid_len);
bool personal_uses_sae(const personal_t *p);
unsigned personal_sae_sequence(const personal_t *p);
size_t personal_sae_request(const personal_t *p, uint8_t *body, size_t capacity);
bool personal_sae_response(personal_t *p, unsigned status, const uint8_t *payload, size_t len);
// Negotiation before the four-way handshake. Use personal_uses_pmf for frames.
bool personal_negotiated_pmf(const personal_t *p);
bool personal_uses_pmf(const personal_t *p);
size_t personal_protect_mgmt(personal_t *p, uint8_t *frame, size_t len, size_t capacity);
const uint8_t *personal_open_mgmt(personal_t *p, const uint8_t *frame, size_t *len,
                                  size_t stripped);
// Switch between validated saved credentials, keeping TKIP countermeasure timers.
void personal_select(personal_t *p, personal_mode_t mode, const uint8_t pmk[32]);
void personal_destroy(personal_t *p);
// Inspect a scan result without resetting the live supplicant or installing keys.
// Zero is incompatible. Otherwise rank the suite this profile can
// negotiate, ignoring stronger suites merely advertised by the AP.
unsigned personal_rank(const personal_t *p, const personal_ies_t *ies);
bool personal_compatible(const personal_t *p, const personal_ies_t *ies);
// Check an unassociated saved WPA/WPA2 profile without changing credentials.
bool personal_saved_compatible(const personal_t *p, personal_mode_t mode, const personal_ies_t *ies);
#ifdef CONFIG_CEDARMAC_WDS
void personal_require_ccmp(personal_t *p);
#endif
bool personal_prepare(personal_t *p, const personal_ies_t *ies, const uint8_t mac[6],
                      const uint8_t bssid[6], const uint8_t *ssid, size_t ssid_len);
size_t personal_assoc_ie(const personal_t *p, uint8_t *dest, size_t capacity);
bool personal_associated(personal_t *p, const uint8_t *ies, size_t len);
bool personal_uses_ft(const personal_t *p);
// An over-the-air transition keeps the mobility-domain state in hostap
// and drops the previous AP's traffic keys. Reset on any failure.
bool personal_ft_start(personal_t *p, const personal_ies_t *target, const uint8_t bssid[6]);
bool personal_ft_authenticated(personal_t *p, const uint8_t *ies, size_t len);
void personal_eapol(personal_t *p, const uint8_t *buf, size_t length, bool encrypted);
bool personal_ready(const personal_t *p);
bool personal_failed(const personal_t *p);
bool personal_has_ptk(const personal_t *p);
bool personal_allows_ht(const personal_t *p);
const char *personal_cipher(const personal_t *p, bool group);
int64_t personal_blocked_until(const personal_t *p);
void personal_poll(void);

// TX accepts one data frame without FCS and returns the new
// length, or 0. On ESP32, transmit the result using the MAC pairwise slot.
// RX returns the authenticated LLC packet, valid until the next RX or reset.
size_t personal_encrypt(personal_t *p, uint8_t *frame, size_t len, size_t capacity);
// Called only with a complete station A-MSDU in a three-address QoS frame.
size_t personal_encrypt_amsdu(personal_t *p, uint8_t *frame, size_t len, size_t capacity);
const uint8_t *personal_decrypt(personal_t *p, const uint8_t *frame, size_t header,
                                size_t *length, int64_t now_ms, size_t stripped);
// Authenticate a unicast QoS MPDU before moving the receive window. The
// replay counter advances only when personal_decrypt releases it in order.
bool personal_check_qos(personal_t *p, const uint8_t *frame, size_t length, size_t stripped);
