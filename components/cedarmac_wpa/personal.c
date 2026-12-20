// SPDX-License-Identifier: MIT
// Use upstream hostap's RSN supplicant directly, with CedarMAC as the driver.
#include "private.h"
#include "common/ieee802_11_defs.h"

// Keep hostap's CONFIG_SAE for its RSN parser, even without the SAE
// exchange. This lets scans report WPA3 and prevents silently selecting
// a PSK on an SAE transition network in a reduced build.
#ifdef CONFIG_CEDARMAC_STA_NO_SAE
enum { SAE_ENABLED = 0 };
#else
enum { SAE_ENABLED = 1 };
#endif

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
#ifndef CONFIG_IEEE80211R
    if (allow_ft) {
        return NULL;
    }
#endif
#ifndef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
    if (mode == PERSONAL_OWE) {
        return NULL;
    }
#endif
    bool derive = mode == PERSONAL_WPA3 || mode == PERSONAL_OWE;
    if (!send || (unsigned)mode > PERSONAL_OWE || (mode == PERSONAL_WPA3 && !SAE_ENABLED) ||
        (!derive && !pmk) || (mode == PERSONAL_OWE && allow_ft)) {
        return NULL;
    }
    personal_t *p = calloc(1, sizeof(*p));
    if (p) {
        p->mode = mode;
        p->pmf_policy = derive ? CEDAR_PMF_REQUIRED :
                        mode == PERSONAL_WPA2 ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
        p->allow_ft = allow_ft;
        p->send = send;
        p->ctx = ctx;
        if (!derive) {
            memcpy(p->pmk, pmk, sizeof(p->pmk));
        }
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
    if (SAE_ENABLED) {
        cedar_sae_destroy(p->exchange);
    }
    wpa_sm_deinit(p->sm);
    // Retain the configured network and TKIP countermeasure times only.
    forced_memzero(&p->sm, sizeof(*p) - offsetof(personal_t, sm));
}

void personal_select(personal_t *p, personal_mode_t mode, const uint8_t pmk[32])
{
    personal_reset(p);
    p->mode = mode;
    forced_memzero(p->password, sizeof(p->password));
    p->password_len = 0;
    p->session = NULL;
    p->pwe = CEDAR_SAE_OFF;
    p->pmf_policy = mode == PERSONAL_WPA2 ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
    memcpy(p->pmk, pmk, 32);
}

bool personal_set_pmf(personal_t *p, cedar_pmf_t policy)
{
    if (!p || p->sm || (unsigned)policy > CEDAR_PMF_REQUIRED ||
        ((p->mode == PERSONAL_WPA3 || p->mode == PERSONAL_OWE) && policy != CEDAR_PMF_REQUIRED) ||
        (p->pwe && policy == CEDAR_PMF_OFF) ||
        (p->mode == PERSONAL_WPA && policy != CEDAR_PMF_OFF)) {
        return false;
    }
    p->pmf_policy = policy;
    return true;
}

void cedar_pmksa_clear(cedar_pmksa_t *session)
{
    forced_memzero(session, sizeof(*session));
}

bool personal_set_sae(personal_t *p, cedar_sae_pwe_t pwe, const uint8_t *password, size_t len,
                      cedar_pmksa_t *session)
{
    if (!SAE_ENABLED || !p || p->mode == PERSONAL_OWE || p->sm || !p->pmf_policy ||
        !pwe || (unsigned)pwe > CEDAR_SAE_BOTH ||
        !password || !len || len > sizeof(p->password)) {
        return false;
    }
    forced_memzero(p->password, sizeof(p->password));
    memcpy(p->password, password, len);
    p->password_len = len;
    p->pwe = pwe;
    p->session = session;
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

static bool ft_suites(const personal_t *p, const personal_ies_t *ies,
                      const struct wpa_ie_data *rsn, int akm)
{
#ifndef CONFIG_IEEE80211R
    return false;
#else
    return p->allow_ft && rsn->proto == WPA_PROTO_RSN && ies->mdie && ies->mdie[1] == 3 &&
           (rsn->key_mgmt & akm) && (rsn->pairwise_cipher & WPA_CIPHER_CCMP) &&
           rsn->group_cipher == WPA_CIPHER_CCMP;
#endif
}

static bool sae_suites(const personal_t *p, const personal_ies_t *ies, const struct wpa_ie_data *rsn)
{
    return SAE_ENABLED && p->pwe && ((rsn->key_mgmt & WPA_KEY_MGMT_SAE) ||
                                    ft_suites(p, ies, rsn, WPA_KEY_MGMT_FT_SAE));
}

static bool can_protect(cedar_pmf_t policy, const struct wpa_ie_data *rsn)
{
    return policy != CEDAR_PMF_OFF && rsn->proto == WPA_PROTO_RSN &&
           (rsn->capabilities & WPA_CAPABILITY_MFPC) &&
           (rsn->pairwise_cipher & WPA_CIPHER_CCMP) && rsn->group_cipher == WPA_CIPHER_CCMP &&
           rsn->mgmt_group_cipher == WPA_CIPHER_AES_128_CMAC;
}

static bool advertises_h2e(const personal_ies_t *ies)
{
    return ies->rsnxe && ies->rsnxe[1] && (ies->rsnxe[2] & BIT(WLAN_RSNX_CAPAB_SAE_H2E));
}

#ifdef CONFIG_CEDARMAC_WDS
void personal_require_ccmp(personal_t *p)
{
    p->ccmp_only = true;
}
#endif

static bool check_suites(const personal_t *p, personal_mode_t mode, cedar_pmf_t policy,
                         const personal_ies_t *ies, struct wpa_ie_data *parsed)
{
    bool rsn = mode != PERSONAL_WPA;
    const uint8_t *ie = rsn ? ies->rsn : ies->wpa;
    if (!ie || wpa_parse_wpa_ie(ie, ie_size(ie), parsed) ||
        (unsigned)parsed->proto != (rsn ? WPA_PROTO_RSN : WPA_PROTO_WPA)) {
        return false;
    }
#ifdef CONFIG_CEDARMAC_WDS
    if (p->ccmp_only && (!rsn || !(parsed->pairwise_cipher & WPA_CIPHER_CCMP) ||
                         parsed->group_cipher != WPA_CIPHER_CCMP)) {
        return false;
    }
#endif
    if (!SAE_ENABLED && wpa_key_mgmt_sae(parsed->key_mgmt)) {
        return false;
    }
    bool pmf = can_protect(policy, parsed);
    if ((policy == CEDAR_PMF_REQUIRED ||
         (rsn && (parsed->capabilities & WPA_CAPABILITY_MFPR))) && !pmf) {
        return false;
    }
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
    if (mode == PERSONAL_OWE) {
        return pmf && parsed->key_mgmt == WPA_KEY_MGMT_OWE &&
               parsed->pairwise_cipher == WPA_CIPHER_CCMP && parsed->group_cipher == WPA_CIPHER_CCMP;
    }
#endif
    if (sae_suites(p, ies, parsed)) {
        // A failed SAE negotiation never authorizes a PSK retry on this offer.
        const uint8_t *ext = ies->rsnxe;
        if (!pmf || (ext && (!ext[1] || ext[1] != 1 + (ext[2] & 15)))) {
            return false;
        }
        bool hash = advertises_h2e(ies) && (p->pwe & CEDAR_SAE_H2E);
        return hash || (!ies->h2e_only && (p->pwe & CEDAR_SAE_HUNT));
    }
    return mode != PERSONAL_WPA3 && !p->sae &&
           ((parsed->key_mgmt & WPA_KEY_MGMT_PSK) || ft_suites(p, ies, parsed, WPA_KEY_MGMT_FT_PSK) ||
            (pmf && (parsed->key_mgmt & WPA_KEY_MGMT_PSK_SHA256))) &&
           (parsed->pairwise_cipher & (WPA_CIPHER_CCMP | WPA_CIPHER_TKIP)) &&
           (parsed->group_cipher == WPA_CIPHER_CCMP || parsed->group_cipher == WPA_CIPHER_TKIP);
}

static bool parse_suites(const personal_t *p, const personal_ies_t *ies, struct wpa_ie_data *parsed)
{
    return check_suites(p, p->mode, p->pmf_policy, ies, parsed);
}

bool personal_saved_compatible(const personal_t *p, personal_mode_t mode, const personal_ies_t *ies)
{
    struct wpa_ie_data parsed;
    cedar_pmf_t policy = mode == PERSONAL_WPA2 ? CEDAR_PMF_OPTIONAL : CEDAR_PMF_OFF;
    return p && ies && (mode == PERSONAL_WPA || mode == PERSONAL_WPA2) && !p->pwe &&
           check_suites(p, mode, policy, ies, &parsed);
}

unsigned personal_rank(const personal_t *p, const personal_ies_t *ies)
{
    struct wpa_ie_data parsed;
    if (!p || !ies || !parse_suites(p, ies, &parsed) ||
        (p->pmf && !can_protect(p->pmf_policy, &parsed)) ||
#ifdef CONFIG_IEEE80211R
        (p->ft && (p->pmf != can_protect(p->pmf_policy, &parsed) ||
                   !ft_suites(p, ies, &parsed, p->sae ? WPA_KEY_MGMT_FT_SAE : WPA_KEY_MGMT_FT_PSK) ||
                   (p->h2e && !advertises_h2e(ies)) ||
                   !wpa_sm_has_ft_keys(p->sm, ies->mdie + 2))) ||
#endif
        (p->pairwise == WPA_CIPHER_CCMP && !(parsed.pairwise_cipher & WPA_CIPHER_CCMP)) ||
        (p->group == WPA_CIPHER_CCMP && parsed.group_cipher != WPA_CIPHER_CCMP)) {
        return 0;
    }
    if (sae_suites(p, ies, &parsed)) {
        return 4;
    }
    return p->mode == PERSONAL_WPA || p->mode == PERSONAL_OWE ? 2 : 3;
}

bool personal_compatible(const personal_t *p, const personal_ies_t *ies)
{
    return personal_rank(p, ies) != 0;
}

#ifdef CONFIG_IEEE80211R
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
#endif

static bool set_ap_ies(personal_t *p, const personal_ies_t *ies)
{
    return !wpa_sm_set_ap_wpa_ie(p->sm, ies->wpa, ie_size(ies->wpa)) &&
           !wpa_sm_set_ap_rsn_ie(p->sm, ies->rsn, ie_size(ies->rsn)) &&
           !wpa_sm_set_ap_rsnxe(p->sm, ies->rsnxe, ie_size(ies->rsnxe));
}

#ifdef CONFIG_IEEE80211R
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
    // The FT builder includes RSNXE in the authenticated element count
    // for H2E. Its caller supplies the corresponding element on the wire.
    if (p->h2e) {
        size_t room = sizeof(p->assoc_ie) - p->ie_len;
        if (wpa_sm_set_assoc_rsnxe_default(p->sm, p->assoc_ie + p->ie_len, &room) || !room) {
            return false;
        }
        p->ie_len += room;
    }
    p->state = WPA_ASSOCIATING;
    return true;
}
#else
bool personal_ft_start(personal_t *p, const personal_ies_t *target, const uint8_t bssid[6])
{
    return false;
}

bool personal_ft_authenticated(personal_t *p, const uint8_t *ies, size_t len)
{
    return false;
}
#endif

static void resume_sae(personal_t *p, const uint8_t mac[6], const uint8_t *ssid, size_t len)
{
    cedar_pmksa_t *s = p->session;
    if (!s || !s->expires) {
        return;
    }
    struct os_reltime now;
    // A normal SAE PMKSA belongs to a single AP. FT uses the supplicant's
    // mobility-domain state and starts with a fresh SAE exchange.
    if (p->sae && !p->ft && s->h2e == p->h2e && !os_get_reltime(&now) && now.sec < s->expires &&
        !memcmp(s->local, mac, 6) && !memcmp(s->ap, p->ap, 6) &&
        len == s->ssid_len && !memcmp(s->ssid, ssid, len)) {
        p->pending_sae = s->keys;
        p->resume_until = s->expires;
    }
    // Consume the entry. Only a completed four-way handshake can restore it.
    cedar_pmksa_clear(s);
}

void personal_save_sae(personal_t *p, const uint8_t mac[6], const uint8_t *ssid, size_t len)
{
    if (!SAE_ENABLED || !p || !p->sae || p->ft || !p->session ||
        p->session->expires || !personal_ready(p)) {
        return;
    }
    cedar_pmksa_t *s = p->session;
    struct os_reltime now;
    if (len > sizeof(s->ssid) || os_get_reltime(&now) ||
        (p->resume_until && now.sec >= p->resume_until)) {
        forced_memzero(&p->pending_sae, sizeof(p->pending_sae));
        return;
    }
    s->expires = p->resume_until ? p->resume_until : (int64_t)now.sec + CEDAR_SAE_LIFETIME_S;
    s->h2e = p->h2e;
    s->keys = p->pending_sae;
    forced_memzero(&p->pending_sae, sizeof(p->pending_sae));
    memcpy(s->ap, p->ap, 6);
    memcpy(s->local, mac, 6);
    memcpy(s->ssid, ssid, len);
    s->ssid_len = len;
}

static bool association_ies(personal_t *p)
{
    p->ie_len = sizeof(p->assoc_ie);
    if (wpa_sm_set_assoc_wpa_ie_default(p->sm, p->assoc_ie, &p->ie_len)) {
        return false;
    }
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
    if (p->mode == PERSONAL_OWE) {
        struct wpabuf *dh = owe_build_assoc_req(p->sm, 19);
        if (!dh || wpabuf_len(dh) > sizeof(p->assoc_ie) - p->ie_len) {
            wpabuf_free(dh);
            return false;
        }
        memcpy(p->assoc_ie + p->ie_len, wpabuf_head(dh), wpabuf_len(dh));
        p->ie_len += wpabuf_len(dh);
        wpabuf_free(dh);
        return true;
    }
#endif
    if (SAE_ENABLED && p->sae) {
        // The Personal-only hostap build has no 802.1X cache. Generate
        // the same PMKID-bearing RSNE for association and EAPOL-Key 2/4.
        if (p->resume_until &&
            (sizeof(p->assoc_ie) - p->ie_len < PMKID_LEN + 4 ||
             wpa_insert_pmkid(p->assoc_ie, &p->ie_len, p->pending_sae.pmkid, true) ||
             wpa_sm_set_assoc_wpa_ie(p->sm, p->assoc_ie, p->ie_len))) {
            return false;
        }
        size_t room = sizeof(p->assoc_ie) - p->ie_len;
        int method = p->h2e ? SAE_PWE_HASH_TO_ELEMENT : SAE_PWE_HUNT_AND_PECK;
        if (wpa_sm_set_param(p->sm, WPA_PARAM_SAE_PWE, method) ||
            wpa_sm_set_assoc_rsnxe_default(p->sm, p->assoc_ie + p->ie_len, &room)) {
            return false;
        }
        p->ie_len += room;
    }
    return true;
}

bool personal_retry_sae(personal_t *p, const uint8_t mac[6], const uint8_t *ssid, size_t len)
{
    if (!SAE_ENABLED || !p || !p->resume_until || !p->sm || p->exchange || personal_has_ptk(p)) {
        return false;
    }
    // The AP may have rebooted. Rebuild both association and EAPOL IEs
    // without the old PMKID. This retry always uses full SAE with PMF.
    p->resume_until = 0;
    forced_memzero(&p->pending_sae, sizeof(p->pending_sae));
    if (wpa_sm_set_assoc_wpa_ie(p->sm, NULL, 0) || !association_ies(p)) {
        return false;
    }
    p->exchange = cedar_sae_start(mac, p->ap, ssid, len, p->password, p->password_len, p->h2e);
    return p->exchange != NULL;
}

bool personal_prepare(personal_t *p, const personal_ies_t *ies, const uint8_t mac[6],
                      const uint8_t ap[6], const uint8_t *ssid, size_t ssid_len)
{
    personal_reset(p);
    bool rsn = p->mode != PERSONAL_WPA;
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
#ifdef CONFIG_IEEE80211R
        .update_ft_ies = ft_elements,
#endif
    };
    p->sm = wpa_sm_init(cb);
    if (!p->sm) {
        free(cb);
        return false;
    }
    memcpy(p->ap, ap, 6);
    p->sae = sae_suites(p, ies, &parsed);
    p->h2e = p->sae && (p->pwe & CEDAR_SAE_H2E) && advertises_h2e(ies);
    unsigned ft_akm = p->sae ? WPA_KEY_MGMT_FT_SAE : WPA_KEY_MGMT_FT_PSK;
    p->ft = ft_suites(p, ies, &parsed, ft_akm);
    p->pmf = can_protect(p->pmf_policy, &parsed);
    int akm = p->mode == PERSONAL_OWE ? WPA_KEY_MGMT_OWE :
              p->ft ? ft_akm : p->sae ? WPA_KEY_MGMT_SAE :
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
    if (!p->sae && p->mode != PERSONAL_OWE) {
        wpa_sm_set_pmk(p->sm, p->pmk, 32, NULL, NULL);
    }
    unsigned mfp = p->sae ? CEDAR_PMF_REQUIRED : p->pmf ? p->pmf_policy : 0;
    if (wpa_sm_set_param(p->sm, WPA_PARAM_PROTO, parsed.proto) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_KEY_MGMT, akm) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_MFP, mfp) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_MGMT_GROUP, p->pmf ? WPA_CIPHER_AES_128_CMAC : 0) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_PAIRWISE, p->pairwise) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_GROUP, p->group) ||
        wpa_sm_set_param(p->sm, WPA_PARAM_RSN_ENABLED, rsn) ||
        !set_ap_ies(p, ies)) {
        personal_reset(p);
        return false;
    }
    if (SAE_ENABLED) {
        resume_sae(p, mac, ssid, ssid_len);
    }
    if (!association_ies(p)) {
        personal_reset(p);
        return false;
    }
    if (SAE_ENABLED && p->sae && !p->resume_until) {
        p->exchange = cedar_sae_start(mac, ap, ssid, ssid_len, p->password, p->password_len, p->h2e);
        if (!p->exchange) {
            personal_reset(p);
            return false;
        }
    }
#ifdef CONFIG_IEEE80211R
    if (p->ft) {
        if (wpa_sm_set_ft_params(p->sm, ies->mdie, ie_size(ies->mdie)) ||
            wpa_ft_add_mdie(p->sm, p->assoc_ie + p->ie_len, sizeof(p->assoc_ie) - p->ie_len,
                            ies->mdie) != 5) {
            personal_reset(p);
            return false;
        }
        p->ie_len += 5;
    }
#endif
    return true;
}

bool personal_uses_sae(const personal_t *p)
{
    return p && p->sae;
}

unsigned personal_sae_sequence(const personal_t *p)
{
    return p && p->exchange ? (p->confirming ? 2 : 1) : 0;
}

size_t personal_sae_request(const personal_t *p, uint8_t *body, size_t capacity)
{
    return SAE_ENABLED && p ? cedar_sae_write(p->exchange, personal_sae_sequence(p), body, capacity) : 0;
}

bool personal_sae_response(personal_t *p, unsigned status, const uint8_t *payload, size_t len)
{
    if (!SAE_ENABLED || !p || !p->exchange) {
        return false;
    }
    if (!p->confirming) {
        if (status == CEDAR_SAE_TOKEN) {
            return cedar_sae_token(p->exchange, payload, len);
        }
        p->confirming = status == (p->h2e ? CEDAR_SAE_HASH : 0) &&
                        cedar_sae_commit(p->exchange, payload, len);
        return p->confirming;
    }
    if (status || !cedar_sae_confirm(p->exchange, payload, len)) {
        return false;
    }
    const cedar_sae_keys_t *keys = cedar_sae_keys(p->exchange);
    if (p->session && !p->ft) {
        p->pending_sae = *keys;
    }
    wpa_sm_set_pmk(p->sm, keys->pmk, sizeof(keys->pmk), NULL, NULL);
    cedar_sae_destroy(p->exchange);
    p->exchange = NULL;
    return true;
}

size_t personal_assoc_ie(const personal_t *p, uint8_t *dest, size_t capacity)
{
    if (!p->sm || p->exchange || p->ie_len > capacity || p->ie_len > sizeof(p->assoc_ie)) {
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
    if (p->exchange) {
        return false;
    }
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_STA
    if (p->mode == PERSONAL_OWE && owe_process_assoc_resp(p->sm, p->ap, ies, len)) {
        return false;
    }
#endif
    if (SAE_ENABLED && p->resume_until) {
        struct os_reltime now;
        if (os_get_reltime(&now) || now.sec >= p->resume_until) {
            return false;
        }
        wpa_sm_set_pmk(p->sm, p->pending_sae.pmk, sizeof(p->pending_sae.pmk), NULL, NULL);
    }
#ifdef CONFIG_IEEE80211R
    if (p->ft) {
        struct wpa_ft_ies info = {0};
        int akm = p->sae ? WPA_KEY_MGMT_FT_SAE : WPA_KEY_MGMT_FT_PSK;
        if (wpa_ft_parse_ies(ies, len, &info, akm, false)) {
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
#endif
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

bool personal_negotiated_pmf(const personal_t *p)
{
    return p && p->pmf;
}

bool personal_uses_pmf(const personal_t *p)
{
    return personal_negotiated_pmf(p) && personal_has_ptk(p);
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
    return p->mode != PERSONAL_WPA && p->pairwise == WPA_CIPHER_CCMP;
}

const char *personal_cipher(const personal_t *p, bool group)
{
    return (group ? p->group : p->pairwise) == WPA_CIPHER_CCMP ? "CCMP" : "TKIP";
}
