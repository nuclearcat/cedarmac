// SPDX-License-Identifier: MIT
#include "private.h"
#include "scan_auth.h"

static scan_cipher_t cipher(unsigned mask)
{
    switch (mask) {
    case WPA_CIPHER_NONE: return SCAN_NONE;
    case WPA_CIPHER_TKIP: return SCAN_TKIP;
    case WPA_CIPHER_CCMP: return SCAN_CCMP;
    case WPA_CIPHER_TKIP | WPA_CIPHER_CCMP: return SCAN_TKIP_CCMP;
    default: return SCAN_OTHER;
    }
}

bool scan_auth(const personal_ies_t *security, scan_auth_t *out)
{
    struct wpa_ie_data fields;
    *out = (scan_auth_t){0};
    const uint8_t *ie = security->wpa;
    if (ie && !wpa_parse_wpa_ie(ie, 2u + ie[1], &fields) && fields.proto == WPA_PROTO_WPA) {
        out->wpa = fields.key_mgmt & WPA_KEY_MGMT_PSK;
    } else if (!security->rsn) {
        return false;
    }
    if ((ie = security->rsn)) {
        if (wpa_parse_wpa_ie(ie, 2u + ie[1], &fields) || fields.proto != WPA_PROTO_RSN) {
            return false;
        }
        out->psk = fields.key_mgmt & (WPA_KEY_MGMT_PSK | WPA_KEY_MGMT_PSK_SHA256 | WPA_KEY_MGMT_FT_PSK);
        out->sae = fields.key_mgmt & (WPA_KEY_MGMT_SAE | WPA_KEY_MGMT_FT_SAE);
        out->owe = fields.key_mgmt & WPA_KEY_MGMT_OWE;
    }
    out->enterprise = fields.key_mgmt & (WPA_KEY_MGMT_IEEE8021X | WPA_KEY_MGMT_IEEE8021X_SHA256);
    out->pairwise = cipher(fields.pairwise_cipher);
    out->group = cipher(fields.group_cipher);
    return true;
}
