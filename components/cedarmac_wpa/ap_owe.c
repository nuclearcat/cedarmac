// SPDX-License-Identifier: MIT
// Supply the driver interface to hostapd's synchronous OWE association path.
#include "includes.h"
#include "common.h"
#include "crypto/crypto.h"
#include "ap/hostapd.h"
#include "ap/sta_info.h"
#include "ap/ieee802_11.h"
#include "ap/ap_drv_ops.h"
#include "ap/wpa_auth.h"
#include "ap_owe.h"

struct response {
    ap_owe_reply_t *reply;
    const uint8_t *peer;
};

int hostapd_drv_update_dh_ie(struct hostapd_data *hapd, const u8 *peer, u16 status,
                             const u8 *ies, size_t len)
{
    struct response *out = hapd->drv_priv;
    ap_owe_reply_t *reply = out->reply;
    if (status || !ies || !len || len > sizeof(reply->ies) || memcmp(peer, out->peer, 6)) {
        return -1;
    }
    memcpy(reply->ies, ies, len);
    reply->len = len;
    return 0;
}

// Hostapd reads the group list, frequency, authenticator and associated
// peer during the call. Keep its full interface types off the radio stack.
struct owe_request {
    struct hostapd_bss_config config;
    struct hostapd_iface iface;
    struct hostapd_data hapd;
    struct sta_info sta;
};

uint16_t ap_owe_prepare(struct wpa_authenticator *auth, struct wpa_state_machine *sm,
                        const uint8_t mac[6], unsigned channel, const uint8_t *rsn,
                        const uint8_t *dh, uint8_t pmk[32], ap_owe_reply_t *reply)
{
    if (!dh || dh[0] != WLAN_EID_EXTENSION || dh[1] < 3 || dh[2] != WLAN_EID_EXT_OWE_DH_PARAM) {
        return WLAN_STATUS_INVALID_ELEMENT;
    }
    if (WPA_GET_LE16(dh + 3) != 19) {
        return WLAN_STATUS_FINITE_CYCLIC_GROUP_NOT_SUPPORTED;
    }
    if (dh[1] != 35) {
        return WLAN_STATUS_INVALID_ELEMENT;
    }
    struct owe_request *r = calloc(1, sizeof(*r));
    if (!r) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    int groups[] = {19, 0};
    r->config.owe_groups = groups;
    r->iface.freq = 2407 + 5 * channel;
    r->hapd.iface = &r->iface;
    r->hapd.conf = &r->config;
    r->hapd.wpa_auth = auth;
    struct response out = {.reply = reply, .peer = mac};
    r->hapd.drv_priv = &out;
    r->sta.wpa_sm = sm;
    memcpy(r->sta.addr, mac, 6);
    reply->len = 0;
    uint16_t status = owe_process_rsn_ie(&r->hapd, &r->sta, rsn + 2, rsn[1],
                                         dh + 3, dh[1] - 1, NULL);
    if (!status) {
        if (reply->len && r->sta.owe_pmk && r->sta.owe_pmk_len == 32 &&
            wpa_auth_sta_key_mgmt(sm) == WPA_KEY_MGMT_OWE && wpa_auth_uses_mfp(sm)) {
            memcpy(pmk, r->sta.owe_pmk, 32);
        } else {
            status = WLAN_STATUS_UNSPECIFIED_FAILURE;
        }
    }
    if (r->sta.owe_ecdh) {
        crypto_ecdh_deinit(r->sta.owe_ecdh);
    }
    bin_clear_free(r->sta.owe_pmk, r->sta.owe_pmk_len);
    free(r);
    return status;
}
