// SPDX-License-Identifier: MIT
// Adapt hostapd's authenticator to one local RSN BSS.
#include "includes.h"
#include "common.h"
#include "ap/wpa_auth.h"
#include "ap/wpa_auth_i.h"
struct hostapd_data;
#include "ap/pmksa_cache_auth.h"
#include "ap/vlan.h"
#include "crypto/sha256.h"
#include "ap_auth.h"
#include "ap_owe.h"
#include "frame_cipher.h"
#include "data_header.h"
#include "port.h"
#include "wmac.h"

typedef struct {
    uint8_t *ies;
    size_t len;
    uint16_t status;
} ft_reply_t;

typedef struct {
    struct wpa_state_machine *sm, *pending;
    uint8_t mac[6], aid;
    bool authorized, failed, fast, validated;
    bool sae, cache_after_join;
    cedar_sae_keys_t keys;
    ft_reply_t *reply;
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
    ap_owe_reply_t *owe;
#endif
    struct temporal_key ptk;
} peer_t;

// hostap keeps its FT cache private to each authenticator by default.
// A co-located pair has one R0 key holder and two distinct R1 holders.
// Keep hostap responsible for key derivation, expiration and destruction.
struct ap_ft_local {
    struct wpa_ft_pmk_cache *cache;
    uint8_t bssid[2][6], domain[2];
    uint8_t clients[4][6];
    int64_t expires[4];
    unsigned next;
};

void ap_ft_local_clear(ap_ft_local_t **slot)
{
    ap_ft_local_t *local = *slot;
    if (local) {
        wpa_ft_pmk_cache_deinit(local->cache);
        free(local);
        *slot = NULL;
    }
}

static ap_ft_local_t *local_holder(const ap_auth_config_t *cfg)
{
    ap_ft_local_t *local = *cfg->ft_local;
    if (!local) {
        local = calloc(1, sizeof(*local));
        if (!local || !(local->cache = wpa_ft_pmk_cache_init())) {
            free(local);
            return NULL;
        }
        memcpy(local->domain, cfg->domain, 2);
        *cfg->ft_local = local;
    }
    if (memcmp(cfg->domain, local->domain, 2)) {
        return NULL;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(local->bssid); ++i) {
        if (is_zero_ether_addr(local->bssid[i]) || !memcmp(local->bssid[i], cfg->mac, 6)) {
            memcpy(local->bssid[i], cfg->mac, 6);
            return local;
        }
    }
    return NULL;
}

static bool fresh_ft_sae(ap_ft_local_t *local, const uint8_t mac[6])
{
    // At most one R0 and two R1 entries per roaming client. A new SAE
    // authentication replaces the previous domain state for that peer.
    struct os_reltime now;
    if (os_get_reltime(&now)) {
        return false;
    }
    unsigned i = 0;
    while (i < ARRAY_SIZE(local->clients) && memcmp(local->clients[i], mac, 6)) {
        ++i;
    }
    if (i == ARRAY_SIZE(local->clients)) {
        i = local->next;
        local->next = (i + 1) % ARRAY_SIZE(local->clients);
    }
    if (!is_zero_ether_addr(local->clients[i])) {
        wpa_ft_pmk_cache_remove(local->cache, local->clients[i]);
    }
    memcpy(local->clients[i], mac, 6);
    local->expires[i] = (int64_t)now.sec + CEDAR_SAE_LIFETIME_S;
    return true;
}

static bool current_ft_sae(ap_ft_local_t *local, const uint8_t mac[6])
{
    // The radio may have been stopped for longer than the cache lifetime.
    // Check the original deadline even before the next hostap timer poll.
    struct os_reltime now;
    if (os_get_reltime(&now)) {
        return false;
    }
    for (unsigned i = 0; i < ARRAY_SIZE(local->clients); ++i) {
        if (!memcmp(local->clients[i], mac, 6)) {
            if (now.sec < local->expires[i]) {
                return true;
            }
            wpa_ft_pmk_cache_remove(local->cache, mac);
            break;
        }
    }
    return false;
}

static bool ft_peer(struct wpa_state_machine *sm)
{
    int suite = wpa_auth_sta_key_mgmt(sm);
    return suite == WPA_KEY_MGMT_FT_PSK || suite == WPA_KEY_MGMT_FT_SAE;
}

struct ap_auth {
    ap_ft_local_t *local;
    struct wpa_ft_pmk_cache *private_cache;
    struct wpa_authenticator *wpa;
    eloop_timeout_handler renew_group;
#ifdef CONFIG_CEDARMAC_AP_STATS
    uint32_t group_generation;
#endif
    uint8_t pmk[32], mac[6], group_id, iface;
    uint8_t password[63], password_len, token_key[32];
    uint8_t cached[WMAC_AP_CLIENTS][6], evict;
    bool ft, owe;
    peer_t peers[WMAC_AP_CLIENTS];
    struct temporal_key gtk[WMAC_GROUP_KEYS];
    struct integrity_key igtk[2];
    struct cipher_buffer work;
    ap_send_key_t send;
    void *ctx;
};

static peer_t *peer(ap_auth_t *a, unsigned aid)
{
    return aid && aid <= WMAC_AP_CLIENTS ? &a->peers[aid - 1] : NULL;
}

static peer_t *lookup(ap_auth_t *a, const uint8_t *addr)
{
    for (unsigned i = 0; addr && i < WMAC_AP_CLIENTS; ++i) {
        peer_t *p = &a->peers[i];
        if (p->aid && !memcmp(p->mac, addr, 6)) {
            return p;
        }
    }
    return NULL;
}

static void disconnected(void *ctx, const uint8_t *addr, uint16_t reason)
{
    (void)reason;
    peer_t *p = lookup(ctx, addr);
    if (p) {
        // The caller releases the state machine after the callback returns.
        p->failed = true;
    }
}

static void port_state(void *ctx, const uint8_t *addr, wpa_eapol_variable var, int value)
{
    peer_t *p = lookup(ctx, addr);
    if (p && var == WPA_EAPOL_authorized) {
        p->authorized = value;
    }
}

static const uint8_t *psk(void *ctx, const uint8_t *addr, const uint8_t *p2p,
                          const uint8_t *prev, size_t *len, int *vlan)
{
    (void)p2p;
    (void)vlan;
    ap_auth_t *a = ctx;
    if (len) {
        *len = sizeof(a->pmk);
    }
    peer_t *p = lookup(a, addr);
    if (prev || !p) {
        return NULL;
    }
    return p->sae || a->owe ? p->keys.pmk : a->pmk;
}

// FT transfers per-station policy too. The Personal AP has one untagged
// interface and no enterprise identities. Reject any incompatible policy.
static int get_vlan(void *ctx, const uint8_t *sta, struct vlan_description *vlan)
{
    *vlan = (struct vlan_description){0};
    return lookup(ctx, sta) ? 0 : -1;
}

static int set_vlan(void *ctx, const uint8_t *sta, struct vlan_description *vlan)
{
    return lookup(ctx, sta) && !vlan->notempty ? 0 : -1;
}

static int no_identity(void *ctx, const uint8_t *sta, const uint8_t *value, size_t len)
{
    (void)value;
    return lookup(ctx, sta) && !len ? 0 : -1;
}

static int key(void *ctx, int vlan, enum wpa_alg alg, const uint8_t *addr, int idx,
               uint8_t *tk, size_t len, enum key_flag flags)
{
    (void)vlan;
    ap_auth_t *a = ctx;
    peer_t *p = lookup(a, addr);
    if (p && p->reply) {
        // During FT authentication hostap first offers a provisional PTK.
        // Keep any live association intact. WPA_ASSOC_FT offers it again
        // after the reassociation request has been validated.
        return -1;
    }
    // Install a PTK only after a successful exchange. Clear EAPOL-Key
    // responses must remain receivable during the initial handshake.
    if (alg == WPA_ALG_NONE) {
        if (p) {
            p->authorized = false;
            forced_memzero(&p->ptk, sizeof(p->ptk));
#ifdef ESP_PLATFORM
            wmac_remove_ap_key(ESP32_WMAC, a->iface, WMAC_PAIRWISE_SLOT + p->aid - 1);
#endif
        }
        return 0;
    }
    if (alg == WPA_ALG_BIP_CMAC_128) {
        static const uint8_t initial[6] = {0};
        return flags == KEY_FLAG_GROUP_TX_DEFAULT && addr &&
               !memcmp(addr, "\xff\xff\xff\xff\xff\xff", 6) &&
               bip_install(a->igtk, idx, tk, len, initial, sizeof(initial)) ? 0 : -1;
    }
    if (alg != WPA_ALG_CCMP || !tk || len != 16 || !addr) {
        return -1;
    }
    struct temporal_key *k;
    if (flags == KEY_FLAG_PAIRWISE_RX_TX && !idx && p) {
        k = &p->ptk;
    } else if (flags == KEY_FLAG_GROUP_TX_DEFAULT && idx > 0 && idx < WMAC_GROUP_KEYS &&
               !memcmp(addr, "\xff\xff\xff\xff\xff\xff", 6)) {
        k = &a->gtk[idx];
        a->group_id = idx;
    } else {
        return -1;
    }
    if (k->alg == alg && !os_memcmp_const(k->material, tk, len)) {
        return 0; // Never rewind packet numbers on a repeated key install.
    }
#ifdef ESP_PLATFORM
    unsigned slot = p ? WMAC_PAIRWISE_SLOT + p->aid - 1 : idx;
    if (!wmac_set_ap_key(ESP32_WMAC, a->iface, slot, p ? p->mac : a->mac, tk)) {
        return -1;
    }
#endif
    forced_memzero(k, sizeof(*k));
    k->alg = alg;
    memcpy(k->material, tk, len);
#ifdef CONFIG_CEDARMAC_AP_STATS
    if (flags == KEY_FLAG_GROUP_TX_DEFAULT) {
        ++a->group_generation;
    }
#endif
    return 0;
}

static int group_sequence(void *ctx, const uint8_t *addr, int idx, uint8_t *seq)
{
    ap_auth_t *a = ctx;
    if (addr || idx <= 0 || idx > 5 || (idx >= 4 && !a->igtk[idx - 4].valid)) {
        return -1;
    }
    uint64_t pn = idx >= 4 ? a->igtk[idx - 4].ipn : a->gtk[idx].tx_pn;
    for (unsigned i = 0; i < 6; ++i) {
        seq[i] = pn >> (i * 8);
    }
    return 0;
}

static int send_key(void *ctx, const uint8_t *addr, const uint8_t *data, size_t len, int encrypt)
{
    ap_auth_t *a = ctx;
    peer_t *p = lookup(a, addr);
    return p && a->send(a->ctx, p->aid, data, len, encrypt) ? 0 : -1;
}

static int each_peer(void *ctx, int (*visit)(struct wpa_state_machine *, void *), void *arg)
{
    ap_auth_t *a = ctx;
    for (unsigned i = 0; i < WMAC_AP_CLIENTS; ++i) {
        if (a->peers[i].sm) {
            int rc = visit(a->peers[i].sm, arg);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}

ap_auth_t *ap_auth_create(const ap_auth_config_t *cfg, ap_send_key_t send, void *ctx)
{
    const uint8_t *mac = cfg->mac, *domain = cfg->domain;
    const char *ssid = cfg->ssid;
#ifndef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
    if (cfg->owe) {
        return NULL;
    }
#endif
    if ((cfg->owe && (cfg->pwe || cfg->pmk || cfg->password || domain)) ||
        (unsigned)cfg->pmf > CEDAR_PMF_REQUIRED || (unsigned)cfg->pwe > CEDAR_SAE_BOTH ||
        (domain && cfg->pwe && (cfg->pmk || !cfg->ft_local)) ||
        (cfg->pwe && (!cfg->pmf || !cfg->password || !cfg->password[0] ||
                      strnlen((const char *)cfg->password, 64) > 63)) ||
        (!cfg->pmk && ((!cfg->pwe && !cfg->owe) || cfg->pmf != CEDAR_PMF_REQUIRED))) {
        return NULL;
    }
    static const struct wpa_auth_callbacks callbacks = {
        .disconnect = disconnected, .set_eapol = port_state, .get_psk = psk,
        .set_key = key, .get_seqnum = group_sequence, .send_eapol = send_key,
        .for_each_sta = each_peer,
        .get_vlan = get_vlan, .set_vlan = set_vlan,
        .set_identity = no_identity, .set_radius_cui = no_identity,
    };
    struct wpa_auth_config config = {
        .wpa = WPA_PROTO_RSN, .wpa_key_mgmt = cfg->pmk ? WPA_KEY_MGMT_PSK : 0,
        .wpa_group = WPA_CIPHER_CCMP, .wpa_pairwise = WPA_CIPHER_CCMP,
        .rsn_pairwise = WPA_CIPHER_CCMP, .eapol_version = 2,
        .wpa_group_update_count = 4, .wpa_pairwise_update_count = 4,
        .wpa_group_rekey = cfg->gtk_rekey_interval ? cfg->gtk_rekey_interval : 3600,
        .wpa_strict_rekey = 1,
        .ieee80211w = (enum mfp_options)cfg->pmf,
        .group_mgmt_cipher = cfg->pmf ? WPA_CIPHER_AES_128_CMAC : 0,
    };
    if (cfg->owe) {
        config.wpa_key_mgmt = WPA_KEY_MGMT_OWE;
        config.disable_pmksa_caching = 1;
    }
    if (cfg->pwe) {
        config.wpa_key_mgmt |= WPA_KEY_MGMT_SAE;
        config.sae_require_mfp = 1;
        config.sae_pwe = cfg->pwe == CEDAR_SAE_BOTH ? SAE_PWE_BOTH :
                         cfg->pwe == CEDAR_SAE_H2E ? SAE_PWE_HASH_TO_ELEMENT : SAE_PWE_HUNT_AND_PECK;
    }
    if (cfg->pmk && cfg->pmf == CEDAR_PMF_REQUIRED) {
        config.wpa_key_mgmt |= WPA_KEY_MGMT_PSK_SHA256;
    }
    ap_ft_local_t *local = NULL;
    if (domain) {
        if (!ssid || !*ssid || strlen(ssid) > sizeof(config.ssid)) {
            return NULL;
        }
        config.ssid_len = strlen(ssid);
        memcpy(config.ssid, ssid, config.ssid_len);
        if (cfg->pwe) {
            local = local_holder(cfg);
            if (!local) {
                return NULL;
            }
            config.wpa_key_mgmt |= WPA_KEY_MGMT_FT_SAE;
        } else {
            config.wpa_key_mgmt |= WPA_KEY_MGMT_FT_PSK;
            config.ft_psk_generate_local = 1;
        }
        memcpy(config.mobility_domain, domain, sizeof(config.mobility_domain));
        memcpy(config.r0_key_holder, local ? local->bssid[0] : mac, 6);
        config.r0_key_holder_len = 6;
        memcpy(config.r1_key_holder, mac, 6);
        config.r0_key_lifetime = CEDAR_SAE_LIFETIME_S;
        config.reassociation_deadline = AP_FT_REASSOC_TU;
    }
    ap_auth_t *a = calloc(1, sizeof(*a));
    if (!a) {
        return NULL;
    }
    a->iface = cfg->iface;
    a->send = send;
    a->ft = domain != NULL;
    a->ctx = ctx;
    memcpy(a->mac, mac, 6);
    if (cfg->pwe) {
        if (os_get_random(a->token_key, sizeof(a->token_key))) {
            free(a);
            return NULL;
        }
        a->password_len = strlen((const char *)cfg->password);
        memcpy(a->password, cfg->password, a->password_len);
    }
    if (cfg->pmk) {
        memcpy(a->pmk, cfg->pmk, sizeof(a->pmk));
    }
#ifdef ESP_PLATFORM
    if (cfg->pmf) {
        wmac_enable_pmf(ESP32_WMAC, a->iface);
    }
#endif
    a->owe = cfg->owe;
    a->wpa = wpa_init(mac, &config, &callbacks, a);
    if (a->wpa && local) {
        a->local = local;
        a->private_cache = a->wpa->ft_pmk_cache;
        a->wpa->ft_pmk_cache = local->cache;
    }
    // Keep hostap's GTK callback for strict renewal on departure. If
    // periodic renewal is disabled, remove the initial timer and turn
    // off automatic rearming before installing keys or admitting peers.
    if (a->wpa) {
        a->renew_group = cedar_timer_handler(a->wpa, config.wpa_group_rekey);
        if (!cfg->gtk_rekey_interval && a->renew_group) {
            eloop_cancel_timeout(a->renew_group, a->wpa, NULL);
            config.wpa_group_rekey = 0;
            if (wpa_reconfig(a->wpa, &config)) {
                ap_auth_destroy(a);
                return NULL;
            }
        }
    }
    if (!a->renew_group || wpa_init_keys(a->wpa) || !a->group_id ||
        (cfg->pmf && !a->igtk[0].valid && !a->igtk[1].valid)) {
        ap_auth_destroy(a);
        return NULL;
    }
    return a;
}

void ap_auth_cancel_ft(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    if (p && p->pending) {
        wpa_auth_sta_deinit(p->pending);
        p->pending = NULL;
    }
}

static void member_left(ap_auth_t *a)
{
    for (unsigned i = 0; i < WMAC_AP_CLIENTS; ++i) {
        if (a->peers[i].sm) {
            // A fast association receives the GTK in its reassociation
            // response, outside hostap's four-way handshake. Schedule
            // the same strict rekey for either kind of departing peer.
            if (eloop_deplete_timeout(0, 500000, a->renew_group, a->wpa, NULL) < 0) {
                eloop_register_timeout(0, 500000, a->renew_group, a->wpa, NULL);
            }
            return;
        }
    }
    // No stations remain to notify. Finish the renewal before the next
    // join can receive the old GTK. Hostap rearms its regular timer.
    eloop_cancel_timeout(a->renew_group, a->wpa, NULL);
    a->renew_group(a->wpa, NULL);
}

void ap_auth_drop(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    if (p) {
        bool member = p->authorized || p->ptk.alg == WPA_ALG_CCMP;
        ap_auth_cancel_ft(a, aid);
        if (p->sm) {
            wpa_auth_sta_deinit(p->sm);
        }
#ifdef ESP_PLATFORM
        wmac_remove_ap_key(ESP32_WMAC, a->iface, WMAC_PAIRWISE_SLOT + aid - 1);
#endif
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
        free(p->owe);
#endif
        forced_memzero(p, sizeof(*p));
        if (member && a->renew_group) {
            member_left(a);
        }
    }
}

void ap_auth_destroy(ap_auth_t *a)
{
    a->renew_group = NULL;
    for (unsigned i = 1; i <= WMAC_AP_CLIENTS; ++i) {
        ap_auth_drop(a, i);
    }
    if (a->wpa) {
        if (a->local) {
            a->wpa->ft_pmk_cache = a->private_cache;
        }
        wpa_deinit(a->wpa);
    }
#ifdef ESP_PLATFORM
    wmac_clear_ap_keys(ESP32_WMAC, a->iface);
#endif
    forced_memzero(a, sizeof(*a));
    free(a);
}

const uint8_t *ap_auth_ie(ap_auth_t *a, size_t *len)
{
    return wpa_auth_get_wpa_ie(a->wpa, len);
}

cedar_sae_t *ap_auth_sae_begin(ap_auth_t *a, const uint8_t mac[6],
                               const uint8_t *ssid, size_t ssid_len, bool h2e)
{
    return cedar_sae_start(a->mac, mac, ssid, ssid_len, a->password, a->password_len, h2e);
}

bool ap_auth_sae_token(ap_auth_t *a, const uint8_t mac[6], uint8_t token[AP_SAE_TOKEN_LEN])
{
    return !hmac_sha256(a->token_key, sizeof(a->token_key), mac, 6, token);
}

static bool init_peer(ap_auth_t *a, peer_t *p, unsigned aid, const uint8_t mac[6])
{
    ap_auth_drop(a, aid);
    p->aid = aid;
    memcpy(p->mac, mac, 6);
    p->sm = wpa_auth_sta_init(a->wpa, mac, NULL);
    return p->sm != NULL;
}

static void ft_response(void *ctx, const uint8_t *dst, uint16_t transaction, uint16_t status,
                        const uint8_t *ies, size_t len)
{
    peer_t *p = ctx;
    if (!p->reply || transaction != 2 || memcmp(p->mac, dst, 6)) {
        return;
    }
    if (status) {
        p->reply->status = status;
    } else if (ies && len && len <= AP_FT_IE_SPACE) {
        memcpy(p->reply->ies, ies, len);
        p->reply->len = len;
        p->reply->status = WLAN_STATUS_SUCCESS;
    }
}

// hostap 2.12.2 selects FT-PSK in the FT authentication parser, but
// requires the negotiated FT-SAE suite before preparing its reply.
// Validate the authentication RSNE and again at reassociation.
static bool validate_ft_sae(ap_auth_t *a, struct wpa_state_machine *sm, unsigned channel,
                            const uint8_t *ies, size_t len)
{
    struct wpa_ft_ies ft = {0};
    if (wpa_ft_parse_ies(ies, len, &ft, WPA_KEY_MGMT_FT_SAE, false)) {
        return false;
    }
    wpa_auth_set_auth_alg(sm, WLAN_AUTH_FT);
    bool ok = ft.rsn && ft.mdie && ft.key_mgmt == WPA_KEY_MGMT_FT_SAE &&
              wpa_validate_wpa_ie(a->wpa, sm, 2407 + 5 * channel, ft.rsn - 2, ft.rsn_len + 2,
                                  ft.rsnxe ? ft.rsnxe - 2 : NULL, ft.rsnxe ? ft.rsnxe_len + 2 : 0,
                                  ft.mdie, ft.mdie_len, NULL, 0, NULL, false) == WPA_IE_OK &&
              wpa_auth_uses_mfp(sm) && wpa_auth_sta_key_mgmt(sm) == WPA_KEY_MGMT_FT_SAE;
    wpa_ft_parse_ies_free(&ft);
    return ok;
}

uint16_t ap_auth_ft(ap_auth_t *a, unsigned aid, const uint8_t mac[6], unsigned channel,
                    const uint8_t *ies, size_t len, uint8_t out[AP_FT_IE_SPACE], size_t *used)
{
    *used = 0;
    peer_t *p = peer(a, aid);
    if (!p || !a->ft || !ies || !len || (p->aid && memcmp(p->mac, mac, 6))) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    ap_auth_cancel_ft(a, aid);
    if (a->local && !current_ft_sae(a->local, mac)) {
        return WLAN_STATUS_INVALID_PMKID;
    }
    p->aid = aid;
    memcpy(p->mac, mac, 6);
    p->pending = wpa_auth_sta_init(a->wpa, mac, NULL);
    if (!p->pending) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    if (a->local && !validate_ft_sae(a, p->pending, channel, ies, len)) {
        ap_auth_cancel_ft(a, aid);
        return WLAN_STATUS_INVALID_ELEMENT;
    }
    // Only local derivation is supported. A deferred key pull or a
    // missing reply cancels the pending exchange.
    ft_reply_t reply = {.ies = out, .status = WLAN_STATUS_UNSPECIFIED_FAILURE};
    p->reply = &reply;
    wpa_ft_process_auth(p->pending, 1, ies, len, ft_response, p);
    p->reply = NULL;
    if (reply.status || p->failed || !ft_peer(p->pending)) {
        ap_auth_cancel_ft(a, aid);
        return reply.status ? reply.status : WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    *used = reply.len;
    return WLAN_STATUS_SUCCESS;
}

static enum wpa_validate_result select_sae(peer_t *p, const cedar_sae_keys_t *fresh)
{
    bool ft = wpa_auth_sta_key_mgmt(p->sm) == WPA_KEY_MGMT_FT_SAE;
    if (!ft && wpa_auth_sta_key_mgmt(p->sm) != WPA_KEY_MGMT_SAE) {
        return fresh ? WPA_INVALID_AKMP : WPA_IE_OK;
    }
    if (!wpa_auth_uses_mfp(p->sm)) {
        return WPA_MGMT_FRAME_PROTECTION_VIOLATION;
    }
    // hostap matches the peer address, PMKID and AKM in the association
    // request. Expiration must hold even before the next timer poll.
    struct rsn_pmksa_cache_entry *entry = wpa_auth_sta_get_pmksa(p->sm);
    if (fresh) {
        if (entry) {
            wpa_auth_sta_clear_pmksa(p->sm, entry);
        }
        p->keys = *fresh;
        p->cache_after_join = !ft;
    } else if (ft) {
        return WPA_INVALID_PMKID;
    } else {
        struct os_reltime now;
        if (!entry || entry->akmp != WPA_KEY_MGMT_SAE || memcmp(entry->spa, p->mac, 6) ||
            entry->pmk_len != sizeof(p->keys.pmk) || os_get_reltime(&now) ||
            entry->expiration <= now.sec) {
            return WPA_INVALID_PMKID;
        }
        memcpy(p->keys.pmk, entry->pmk, sizeof(p->keys.pmk));
        memcpy(p->keys.pmkid, entry->pmkid, sizeof(p->keys.pmkid));
    }
    p->sae = true;
    wpa_auth_add_sae_pmkid(p->sm, p->keys.pmkid);
    return WPA_IE_OK;
}

uint16_t ap_auth_prepare(ap_auth_t *a, unsigned aid, const uint8_t mac[6], unsigned channel,
                         const ap_auth_request_t *request)
{
    peer_t *p = peer(a, aid);
    const uint8_t *rsn = request->rsn, *mdie = request->mdie;
    const uint8_t *ext = request->rsnxe;
    bool sae = request->sae != NULL;
    if (!p || !rsn || rsn[0] != WLAN_EID_RSN || (sae && request->fast) ||
        (a->owe && (request->fast || sae || !request->owe_dh)) ||
        (ext && (!ext[1] || ext[1] != 1 + (ext[2] & 15))) ||
        (sae && request->h2e && (!ext || !(ext[2] & BIT(WLAN_RSNX_CAPAB_SAE_H2E))))) {
        return WLAN_STATUS_INVALID_ELEMENT;
    }
    if (request->fast) {
        if (!p->pending || p->failed || memcmp(mac, p->mac, 6)) {
            return WLAN_STATUS_INVALID_ELEMENT;
        }
    } else if (!init_peer(a, p, aid, mac)) {
        return WLAN_STATUS_UNSPECIFIED_FAILURE;
    }
    struct wpa_state_machine *sm = request->fast ? p->pending : p->sm;
    wpa_auth_set_auth_alg(sm, sae ? WLAN_AUTH_SAE : request->fast ? WLAN_AUTH_FT : WLAN_AUTH_OPEN);
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
    if (a->owe) {
        p->owe = malloc(sizeof(*p->owe));
        uint16_t status = WLAN_STATUS_UNSPECIFIED_FAILURE;
        if (p->owe) {
            status = ap_owe_prepare(a->wpa, sm, mac, channel, rsn, request->owe_dh,
                                    p->keys.pmk, p->owe);
        }
        if (status) {
            ap_auth_drop(a, aid);
        } else {
            p->validated = true;
        }
        return status;
    }
#endif
    enum wpa_validate_result result = wpa_validate_wpa_ie(
        a->wpa, sm, 2407 + 5 * channel, rsn, 2u + rsn[1], ext, ext ? 2u + ext[1] : 0,
        mdie ? mdie + 2 : NULL, mdie ? mdie[1] : 0, NULL, 0, NULL, false);
    if (result == WPA_IE_OK && !request->fast) {
        result = select_sae(p, request->sae);
        if (result == WPA_IE_OK && p->sae && ft_peer(sm) && !fresh_ft_sae(a->local, mac)) {
            result = WPA_INVALID_PMKID;
        }
    }
    if (result != WPA_IE_OK ||
        (request->fast && (!ft_peer(sm) ||
                           wpa_ft_validate_reassoc(sm, request->ies, request->len) != WLAN_STATUS_SUCCESS))) {
        if (request->fast) {
            ap_auth_cancel_ft(a, aid);
        } else {
            ap_auth_drop(a, aid);
        }
        return result == WPA_INVALID_PMKID ? WLAN_STATUS_INVALID_PMKID : WLAN_STATUS_INVALID_ELEMENT;
    }
    if (request->fast) {
        p->pending = NULL;
        ap_auth_drop(a, aid);
        p->sm = sm;
        p->fast = true;
        p->sae = wpa_auth_sta_key_mgmt(sm) == WPA_KEY_MGMT_FT_SAE;
        p->aid = aid;
        memcpy(p->mac, mac, 6);
    }
    p->validated = true;
    return WLAN_STATUS_SUCCESS;
}

bool ap_auth_assoc_ies(ap_auth_t *a, unsigned aid, const uint8_t *request, size_t len,
                       bool reassoc, uint8_t *out, size_t *used)
{
    *used = 0;
    peer_t *p = peer(a, aid);
    if (!p || !p->sm || !p->validated) {
        return false;
    }
#ifdef CONFIG_ESP_WIFI_ENABLE_WPA3_OWE_SOFTAP
    if (a->owe) {
        _Static_assert(sizeof(p->owe->ies) <= AP_FT_IE_SPACE, "OWE response space");
        if (!p->owe || !p->owe->len) {
            return false;
        }
        *used = p->owe->len;
        memcpy(out, p->owe->ies, *used);
        return true;
    }
#endif
    if (!ft_peer(p->sm)) {
        return true;
    }
    int algorithm = p->fast ? WLAN_AUTH_FT : p->sae ? WLAN_AUTH_SAE : WLAN_AUTH_OPEN;
    bool rsnxe = p->fast && p->sae;
    uint8_t *end = wpa_sm_write_assoc_resp_ies(p->sm, out, AP_FT_IE_SPACE, algorithm,
                                               request, len, !rsnxe, reassoc, 0);
    if (!end || end <= out || end > out + AP_FT_IE_SPACE) {
        return false;
    }
    if (rsnxe) {
        int n = wpa_write_rsnxe(&a->wpa->conf, end, out + AP_FT_IE_SPACE - end);
        if (n < 0) {
            return false;
        }
        end += n;
    }
    *used = end - out;
    return true;
}

bool ap_auth_start(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    if (!p || !p->sm || !p->validated || p->failed ||
        (p->fast && wpa_auth_sm_event(p->sm, WPA_ASSOC_FT)) ||
        wpa_auth_sta_associated(a->wpa, p->sm)) {
        return false;
    }
    if (p->fast) {
        p->authorized = !p->failed && p->ptk.alg == WPA_ALG_CCMP;
        return p->authorized;
    }
    return true;
}

void ap_auth_input(ap_auth_t *a, unsigned aid, const uint8_t *message, size_t len)
{
    peer_t *p = peer(a, aid);
    if (p && p->sm && !p->failed && len >= 4 && len <= 1500 && message[1] == 3 &&
        WPA_GET_BE16(message + 2) == len - 4) {
        // The authenticator takes a writable EAPOL buffer. RX DMA is borrowed.
        uint8_t *copy = os_memdup(message, len);
        if (copy) {
            wpa_receive(a->wpa, p->sm, copy, len);
            free(copy);
        }
    }
}

static void remember_sae(ap_auth_t *a, peer_t *p)
{
    // Bound hostap's per-BSS cache to one entry per possible client.
    // Replace an existing address in place. Resumption never extends
    // the original one-hour lifetime or reuses any traffic keys.
    unsigned i = 0;
    while (i < WMAC_AP_CLIENTS && memcmp(a->cached[i], p->mac, 6)) {
        ++i;
    }
    if (i == WMAC_AP_CLIENTS) {
        i = a->evict;
        a->evict = (i + 1) % WMAC_AP_CLIENTS;
        if (!is_zero_ether_addr(a->cached[i])) {
            wpa_auth_pmksa_remove(a->wpa, a->cached[i]);
        }
    }
    memcpy(a->cached[i], p->mac, 6);
    wpa_auth_pmksa_add2(a->wpa, p->mac, p->keys.pmk, sizeof(p->keys.pmk),
                        p->keys.pmkid, CEDAR_SAE_LIFETIME_S, WPA_KEY_MGMT_SAE, NULL, false);
    p->cache_after_join = false;
}

bool ap_auth_ready(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    bool ready = p && p->authorized && !p->failed && p->ptk.alg == WPA_ALG_CCMP;
    if (ready && p->cache_after_join) {
        remember_sae(a, p);
    }
    return ready;
}

bool ap_auth_uses_sae(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    return p && p->validated && p->sae;
}

bool ap_auth_uses_ft(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    return p && p->sm && ft_peer(p->sm);
}

#ifdef CONFIG_CEDARMAC_AP_STATS
uint32_t ap_auth_group_generation(const ap_auth_t *a)
{
    return a ? a->group_generation : 0;
}
#endif

bool ap_auth_uses_pmf(ap_auth_t *a, unsigned aid)
{
    peer_t *p = a ? peer(a, aid) : NULL;
    return p && p->sm && p->ptk.alg == WPA_ALG_CCMP && wpa_auth_uses_mfp(p->sm);
}

size_t ap_auth_protect_mgmt(ap_auth_t *a, unsigned aid, uint8_t *f, size_t len,
                            size_t capacity)
{
    if (!ap_auth_uses_pmf(a, aid) || len < 24 || (f[0] & 0x0c) ||
        memcmp(f + 4, peer(a, aid)->mac, 6) || memcmp(f + 10, a->mac, 6) ||
        memcmp(f + 16, a->mac, 6)) {
        return 0;
    }
    return ccmp_encrypt(&a->work, &peer(a, aid)->ptk, 0, f, 24, len, capacity);
}

const uint8_t *ap_auth_open_mgmt(ap_auth_t *a, unsigned aid, const uint8_t *f,
                                 size_t *len, size_t stripped)
{
    if (!ap_auth_uses_pmf(a, aid) || *len < 24 ||
        memcmp(f + 4, a->mac, 6) || memcmp(f + 10, peer(a, aid)->mac, 6) ||
        memcmp(f + 16, a->mac, 6)) {
        return NULL;
    }
    return ccmp_open_mgmt(&a->work, &peer(a, aid)->ptk, f, len, stripped);
}

bool ap_auth_failed(ap_auth_t *a, unsigned aid)
{
    peer_t *p = peer(a, aid);
    return !p || p->failed;
}

size_t ap_auth_encrypt(ap_auth_t *a, unsigned aid, uint8_t *f, size_t len,
                       size_t cap, uint8_t *slot)
{
    peer_t *p = peer(a, aid);
    if (len < 24 || (f[0] != 8 && f[0] != 0x88) || !ap_data_direction(f, false) ||
        len < data_header_size(f) ||
        (f[0] == 0x88 && (!aid || (f[data_address_end(f)] & 0x88))) ||
        (aid ? !p || !ap_auth_ready(a, aid) || memcmp(f + 4, p->mac, 6) : !(f[4] & 1))) {
        return 0;
    }
    *slot = aid ? WMAC_PAIRWISE_SLOT + aid - 1 : a->group_id;
    struct temporal_key *k = aid ? &p->ptk : &a->gtk[a->group_id];
    return ccmp_encrypt(&a->work, k, aid ? 0 : a->group_id, f, data_header_size(f), len, cap);
}

const uint8_t *ap_auth_decrypt(ap_auth_t *a, unsigned aid, const uint8_t *f,
                                size_t hdr, size_t *length, size_t stripped, bool commit)
{
    peer_t *p = peer(a, aid);
    if (!p || !ap_auth_ready(a, aid) || *length < 24 || !ap_data_direction(f, true) ||
        (f[0] & 0x0c) != 8 ||
        memcmp(f + 10, p->mac, 6)) {
        return NULL;
    }
    return ccmp_decrypt(&a->work, &p->ptk, f, hdr, length, stripped, commit);
}
