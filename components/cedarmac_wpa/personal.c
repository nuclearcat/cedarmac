// SPDX-License-Identifier: MIT
// Use upstream hostap's RSN supplicant directly, with CedarMAC as the driver.
#include "private.h"

static void set_state(void *arg, enum wpa_states state)
{
    ((personal_t *)arg)->state = state;
}

static enum wpa_states get_state(void *arg)
{
    return ((personal_t *)arg)->state;
}

static void disconnect(void *arg, uint16_t reason)
{
    (void)reason;
    ((personal_t *)arg)->failed = true;
}

static void reconnect(void *arg)
{
    disconnect(arg, 0);
}

static void *network(void *arg)
{
    return arg;
}

static int bssid(void *arg, uint8_t *out)
{
    memcpy(out, ((personal_t *)arg)->ap, 6);
    return 0;
}

static int get_beacon(void *arg)
{
    (void)arg;
    // The IE copies supplied at selection must exist for the M3 comparison.
    return -1;
}

static void cancel_timeout(void *arg)
{
    (void)arg; // sta_tick owns the handshake deadline.
}

static int protection(void *arg, const uint8_t *peer, int mode, int type)
{
    (void)arg;
    (void)peer;
    (void)mode;
    (void)type;
    // The station enforces protection on every data frame.
    return 0;
}

static uint8_t *alloc_eapol(void *arg, uint8_t type, const void *data, uint16_t len,
                            size_t *total, void **body)
{
    (void)arg;
    *total = len + 4;
    uint8_t *out = calloc(1, *total);
    if (!out) {
        return NULL;
    }
    out[0] = 1; // IEEE 802.1X-2001, compatible with WPA and RSN
    out[1] = type;
    WPA_PUT_BE16(out + 2, len);
    if (data) {
        memcpy(out + 4, data, len);
    }
    if (body) {
        *body = out + 4;
    }
    return out;
}

static int send_eapol(void *arg, const uint8_t *dest, uint16_t proto,
                      const uint8_t *buf, size_t len)
{
    personal_t *p = arg;
    if (proto != 0x888e || memcmp(dest, p->ap, 6) || !p->send(p->ctx, buf, len)) {
        return -1;
    }
    return 0;
}

static int set_key(void *arg, int link, enum wpa_alg alg, const uint8_t *addr, int idx,
                   int tx, const uint8_t *seq, size_t slen, const uint8_t *key, size_t len,
                   enum key_flag flags)
{
    personal_t *p = arg;
    (void)tx;
    if (alg == WPA_ALG_BIP_CMAC_128) {
        return p->pmf && link == -1 && flags == KEY_FLAG_GROUP_RX &&
               bip_install(p->igtk, idx, key, len, seq, slen) ? 0 : -1;
    }
    // Decline the optional RX-only optimization. Message 4 must leave with
    // the previous protection (plaintext during the first handshake).
    if (link != -1 || idx < 0 || idx >= WMAC_GROUP_KEYS || slen > 6 || (slen && !seq) ||
        !key || !((alg == WPA_ALG_CCMP && len == 16) || (alg == WPA_ALG_TKIP && len == 32))) {
        return -1;
    }
    struct temporal_key *slot;
    if (flags == KEY_FLAG_PAIRWISE_RX_TX && idx == 0 && addr && !memcmp(addr, p->ap, 6)) {
        slot = &p->ptk;
    } else if (flags == KEY_FLAG_GROUP_RX) {
        slot = &p->gtk[idx];
    } else {
        return -1;
    }
    int cipher = slot == &p->ptk ? p->pairwise : p->group;
    if (alg != wpa_cipher_to_alg(cipher)) {
        return -1;
    }
    // Never rewind the packet counters on an EAPOL retransmission.
    if (slot->alg == alg && !os_memcmp_const(slot->material, key, len)) {
        return 0;
    }
    uint64_t rsc = 0;
    for (size_t i = 0; i < slen; ++i) {
        rsc |= (uint64_t)seq[i] << (8 * i);
    }
#ifdef ESP_PLATFORM
    unsigned index = slot == &p->ptk ? WMAC_PAIRWISE_SLOT : (unsigned)idx;
    if (p->pmf) {
        wmac_enable_pmf(ESP32_WMAC, 0);
    }
    wmac_cipher_t cipher_type = alg == WPA_ALG_CCMP ? WMAC_CCMP : WMAC_TKIP;
    if (!wmac_set_key(ESP32_WMAC, index, p->ap, cipher_type, key, &p->next_group)) {
        return -1;
    }
#endif
    forced_memzero(slot, sizeof(*slot));
    slot->alg = alg;
    memcpy(slot->material, key, len);
    for (size_t i = 0; i < ARRAY_SIZE(slot->rx_pn); ++i) {
        slot->rx_pn[i] = rsc;
    }
    return 0;
}

personal_t *personal_create(personal_mode_t mode, const uint8_t pmk[32], bool allow_ft,
                            personal_send_t send, void *ctx)
{
    if (!pmk || !send || (mode != PERSONAL_WPA && mode != PERSONAL_WPA2)) {
        return NULL;
    }
    personal_t *p = calloc(1, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->pmf_policy = mode == PERSONAL_WPA2 ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
        p->allow_ft = allow_ft;
        p->send = send;
        p->ctx = ctx;
        memcpy(p->pmk, pmk, 32);
    }
    return p;
}

void personal_reset(personal_t *p)
{
    if (!p) {
        return;
    }
#ifdef ESP_PLATFORM
    if (p->sm) {
        wmac_clear_keys(ESP32_WMAC);
    }
#endif
    wpa_sm_deinit(p->sm);
    // Retain the configured network and TKIP countermeasure times only.
    forced_memzero(&p->sm, sizeof(*p) - offsetof(personal_t, sm));
}

void personal_select(personal_t *p, personal_mode_t mode, const uint8_t pmk[32])
{
    personal_reset(p);
    p->mode = mode;
    p->pmf_policy = mode == PERSONAL_WPA2 ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
    memcpy(p->pmk, pmk, 32);
}

bool personal_set_pmf(personal_t *p, cedar_pmf_t policy)
{
    if (!p || p->sm || (unsigned)policy > CEDAR_PMF_REQUIRED ||
        (p->mode == PERSONAL_WPA && policy != CEDAR_PMF_OFF)) {
        return false;
    }
    p->pmf_policy = policy;
    return true;
}

void personal_destroy(personal_t *p)
{
    if (p) {
        personal_reset(p);
        forced_memzero(p, sizeof(*p));
        free(p);
    }
}

static size_t ie_size(const uint8_t *ie)
{
    return ie ? 2u + ie[1] : 0;
}

static bool ft_suites(const personal_t *p, const personal_ies_t *ies, const struct wpa_ie_data *rsn)
{
    return p->allow_ft && rsn->proto == WPA_PROTO_RSN && ies->mdie && ies->mdie[1] == 3 &&
           (rsn->key_mgmt & WPA_KEY_MGMT_FT_PSK) && (rsn->pairwise_cipher & WPA_CIPHER_CCMP) &&
           rsn->group_cipher == WPA_CIPHER_CCMP;
}

static bool can_protect(const personal_t *p, const struct wpa_ie_data *rsn)
{
    return p->pmf_policy != CEDAR_PMF_OFF && rsn->proto == WPA_PROTO_RSN &&
           (rsn->capabilities & WPA_CAPABILITY_MFPC) &&
           (rsn->pairwise_cipher & WPA_CIPHER_CCMP) && rsn->group_cipher == WPA_CIPHER_CCMP &&
           rsn->mgmt_group_cipher == WPA_CIPHER_AES_128_CMAC;
}

static bool parse_suites(const personal_t *p, const personal_ies_t *ies, struct wpa_ie_data *parsed)
{
    bool rsn = p->mode == PERSONAL_WPA2;
    const uint8_t *ie = rsn ? ies->rsn : ies->wpa;
    if (!ie || wpa_parse_wpa_ie(ie, ie_size(ie), parsed) ||
        (unsigned)parsed->proto != (rsn ? WPA_PROTO_RSN : WPA_PROTO_WPA)) {
        return false;
    }
    bool pmf = can_protect(p, parsed);
    if ((p->pmf_policy == CEDAR_PMF_REQUIRED ||
         (rsn && (parsed->capabilities & WPA_CAPABILITY_MFPR))) && !pmf) {
        return false;
    }
    return ((parsed->key_mgmt & WPA_KEY_MGMT_PSK) || ft_suites(p, ies, parsed) ||
            (pmf && (parsed->key_mgmt & WPA_KEY_MGMT_PSK_SHA256))) &&
           (parsed->pairwise_cipher & (WPA_CIPHER_CCMP | WPA_CIPHER_TKIP)) &&
           (parsed->group_cipher == WPA_CIPHER_CCMP || parsed->group_cipher == WPA_CIPHER_TKIP);
}

bool personal_compatible(const personal_t *p, const personal_ies_t *ies)
{
    struct wpa_ie_data parsed;
    return p && ies && parse_suites(p, ies, &parsed) &&
           (!p->pmf || can_protect(p, &parsed)) &&
           (!p->ft || p->pmf == can_protect(p, &parsed)) &&
           (!p->ft || (ft_suites(p, ies, &parsed) && wpa_sm_has_ft_keys(p->sm, ies->mdie + 2))) &&
           (p->pairwise != WPA_CIPHER_CCMP || (parsed.pairwise_cipher & WPA_CIPHER_CCMP)) &&
           (p->group != WPA_CIPHER_CCMP || parsed.group_cipher == WPA_CIPHER_CCMP);
}

static int ft_elements(void *ctx, const uint8_t *domain, const uint8_t *ies, size_t len)
{
    personal_t *p = ctx;
    if (!p->transitioning || !domain || !ies || !len || len > sizeof(p->assoc_ie) ||
        memcmp(domain, wpa_sm_get_ft_md(p->sm), 2)) {
        return -1;
    }
    memcpy(p->assoc_ie, ies, len);
    p->ie_len = len;
    return 0;
}

static bool set_ap_ies(personal_t *p, const personal_ies_t *ies)
{
    return !wpa_sm_set_ap_wpa_ie(p->sm, ies->wpa, ie_size(ies->wpa)) &&
           !wpa_sm_set_ap_rsn_ie(p->sm, ies->rsn, ie_size(ies->rsn)) &&
           !wpa_sm_set_ap_rsnxe(p->sm, ies->rsnxe, ie_size(ies->rsnxe));
}

bool personal_ft_start(personal_t *p, const personal_ies_t *target, const uint8_t bssid[6])
{
    if (!p || !p->ft || !personal_ready(p) || !personal_compatible(p, target) ||
        !memcmp(p->ap, bssid, 6) || !set_ap_ies(p, target)) {
        return false;
    }
#ifdef ESP_PLATFORM
    wmac_clear_keys(ESP32_WMAC);
#endif
    forced_memzero(&p->ptk, sizeof(p->ptk));
    forced_memzero(p->gtk, sizeof(p->gtk));
    forced_memzero(p->igtk, sizeof(p->igtk));
    forced_memzero(&p->work, sizeof(p->work));
    p->next_group = 0;
    p->transitioning = true;
    p->state = WPA_AUTHENTICATING;
    memcpy(p->ap, bssid, 6);
    wpa_reset_ft_completed(p->sm);
    p->ie_len = 0;
    // Hostap hands the generated request to ft_elements. Require both
    // successful status and actual elements before transmitting.
    return !wpa_ft_prepare_auth_request(p->sm, target->mdie) && p->ie_len;
}

bool personal_ft_authenticated(personal_t *p, const uint8_t *ies, size_t len)
{
    if (!p || !p->transitioning || p->state != WPA_AUTHENTICATING) {
        return false;
    }
    p->ie_len = 0;
    if (wpa_ft_process_response(p->sm, ies, len, 0, p->ap, NULL, 0) ||
        !wpa_ft_is_completed(p->sm) || !p->ie_len) {
        return false;
    }
    p->state = WPA_ASSOCIATING;
    return true;
}

bool personal_prepare(personal_t *p, const personal_ies_t *ies, const uint8_t mac[6],
                      const uint8_t ap[6], const uint8_t *ssid, size_t ssid_len)
{
    personal_reset(p);
    bool rsn = p->mode == PERSONAL_WPA2;
    struct wpa_ie_data parsed;
    if (ssid_len > 32 || !parse_suites(p, ies, &parsed)) {
        return false;
    }

    struct wpa_sm_ctx *cb = calloc(1, sizeof(*cb));
    if (!cb) {
        return false;
    }
    *cb = (struct wpa_sm_ctx){
        .ctx = p, .set_state = set_state, .get_state = get_state,
        .deauthenticate = disconnect, .reconnect = reconnect, .set_key = set_key,
        .get_network_ctx = network, .get_bssid = bssid, .ether_send = send_eapol,
        .get_beacon_ie = get_beacon, .cancel_auth_timeout = cancel_timeout,
        .alloc_eapol = alloc_eapol, .mlme_setprotection = protection,
        .update_ft_ies = ft_elements,
    };
    p->sm = wpa_sm_init(cb);
    if (!p->sm) {
        free(cb);
        return false;
    }
    memcpy(p->ap, ap, 6);
    p->ft = ft_suites(p, ies, &parsed);
    p->pmf = can_protect(p, &parsed);
    int akm = p->ft ? WPA_KEY_MGMT_FT_PSK :
              p->pmf && (parsed.key_mgmt & WPA_KEY_MGMT_PSK_SHA256) ?
              WPA_KEY_MGMT_PSK_SHA256 : WPA_KEY_MGMT_PSK;
    p->pairwise = (parsed.pairwise_cipher & WPA_CIPHER_CCMP) ? WPA_CIPHER_CCMP : WPA_CIPHER_TKIP;
    p->group = parsed.group_cipher;
    struct rsn_supp_config config = {
        .network_ctx = p, .ssid = ssid, .ssid_len = ssid_len,
        .allowed_pairwise_cipher = p->pairwise,
    };
    wpa_sm_set_config(p->sm, &config);
    wpa_sm_set_own_addr(p->sm, mac);
    wpa_sm_set_pmk(p->sm, p->pmk, 32, NULL, NULL);
    p->ie_len = sizeof(p->assoc_ie);
    if (wpa_sm_set_param(p->sm, WPA_PARAM_PROTO, parsed.proto) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_KEY_MGMT, akm) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_MFP, p->pmf ? p->pmf_policy : 0) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_MGMT_GROUP, p->pmf ? WPA_CIPHER_AES_128_CMAC : 0) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_PAIRWISE, p->pairwise) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_GROUP, p->group) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_RSN_ENABLED, rsn) ||
        !set_ap_ies(p, ies) ||
        wpa_sm_set_assoc_wpa_ie_default(p->sm, p->assoc_ie, &p->ie_len)) {
        personal_reset(p);
        return false;
    }
    if (p->ft) {
        if (wpa_sm_set_ft_params(p->sm, ies->mdie, ie_size(ies->mdie)) ||
            wpa_ft_add_mdie(p->sm, p->assoc_ie + p->ie_len, sizeof(p->assoc_ie) - p->ie_len,
                            ies->mdie) != 5) {
            personal_reset(p);
            return false;
        }
        p->ie_len += 5;
    }
    return true;
}

size_t personal_assoc_ie(const personal_t *p, uint8_t *dest, size_t capacity)
{
    if (!p->sm || p->ie_len > capacity || p->ie_len > sizeof(p->assoc_ie)) {
        return 0;
    }
    memcpy(dest, p->assoc_ie, p->ie_len);
    return p->ie_len;
}

bool personal_uses_ft(const personal_t *p)
{
    return p && p->ft;
}

bool personal_associated(personal_t *p, const uint8_t *ies, size_t len)
{
    if (p->ft) {
        struct wpa_ft_ies info = {0};
        if (wpa_ft_parse_ies(ies, len, &info, WPA_KEY_MGMT_FT_PSK, false)) {
            return false;
        }
        bool valid = info.mdie && info.mdie_len == 3 && info.ftie && info.r0kh_id &&
                     info.r0kh_id_len && info.r1kh_id &&
                     !memcmp(info.mdie, wpa_sm_get_ft_md(p->sm), 2);
        wpa_ft_parse_ies_free(&info);
        if (!valid || (p->transitioning && (p->state != WPA_ASSOCIATING ||
                       wpa_ft_validate_reassoc_resp(p->sm, ies, len, p->ap))) ||
            wpa_sm_set_ft_params(p->sm, ies, len)) {
            return false;
        }
    }
    p->state = WPA_ASSOCIATED;
    wpa_sm_notify_assoc(p->sm, p->ap);
    if (p->transitioning) {
        p->transitioning = false;
        return personal_ready(p);
    }
    return true;
}

void personal_eapol(personal_t *p, const uint8_t *buf, size_t length, bool encrypted)
{
    if (p->sm && length >= 4 && buf[1] == 3 && WPA_GET_BE16(buf + 2) <= length - 4) {
        wpa_sm_rx_eapol(p->sm, p->ap, buf, length,
                        encrypted ? FRAME_ENCRYPTED : FRAME_NOT_ENCRYPTED);
    }
}

bool personal_ready(const personal_t *p)
{
    if (!p->failed && p->state == WPA_COMPLETED && personal_has_ptk(p) &&
        (!p->pmf || p->igtk[0].valid || p->igtk[1].valid)) {
        for (size_t i = 0; i < WMAC_GROUP_KEYS; ++i) {
            if (p->gtk[i].alg != WPA_ALG_NONE) {
                return true;
            }
        }
    }
    return false;
}

bool personal_has_ptk(const personal_t *p)
{
    return p->ptk.alg != WPA_ALG_NONE;
}

bool personal_uses_pmf(const personal_t *p)
{
    return p && p->pmf && personal_has_ptk(p);
}

size_t personal_protect_mgmt(personal_t *p, uint8_t *f, size_t len, size_t capacity)
{
    if (!personal_uses_pmf(p) || p->failed || len < 24 || (f[0] & 0x0c) ||
        memcmp(f + 4, p->ap, 6) || memcmp(f + 16, p->ap, 6)) {
        return 0;
    }
#ifdef ESP_PLATFORM
    if (!wmac_has_pairwise_key(ESP32_WMAC)) {
        return 0;
    }
#endif
    return ccmp_encrypt(&p->work, &p->ptk, 0, f, 24, len, capacity);
}

const uint8_t *personal_open_mgmt(personal_t *p, const uint8_t *f, size_t *len, size_t stripped)
{
    if (!personal_uses_pmf(p) || p->failed || *len < 24 ||
        memcmp(f + 10, p->ap, 6) || memcmp(f + 16, p->ap, 6)) {
        return NULL;
    }
    if (f[4] & 1) {
        return !stripped && bip_verify(p->igtk, f, len) ? f : NULL;
    }
    return ccmp_open_mgmt(&p->work, &p->ptk, f, len, stripped);
}

bool personal_failed(const personal_t *p)
{
    return p->failed;
}

int64_t personal_blocked_until(const personal_t *p)
{
    return p->blocked_until;
}

bool personal_allows_ht(const personal_t *p)
{
    return p->mode == PERSONAL_WPA2 && p->pairwise == WPA_CIPHER_CCMP;
}

const char *personal_cipher(const personal_t *p, bool group)
{
    return (group ? p->group : p->pairwise) == WPA_CIPHER_CCMP ? "CCMP" : "TKIP";
}
