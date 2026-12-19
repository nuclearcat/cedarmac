// SPDX-License-Identifier: MIT
#include "includes.h"
#include "common.h"
#include "common/ieee802_11_defs.h"
#include "common/sae.h"
#include "common/wpa_common.h"
#include "sae_exchange.h"

struct cedar_sae {
    struct sae_data exchange;
    cedar_sae_keys_t keys;
    bool h2e, committed, accepted;
    size_t commit_len;
    uint8_t commit[CEDAR_SAE_MAX_BODY - 6], peer_commit[CEDAR_SAE_COMMIT_LEN];
    uint8_t confirm[CEDAR_SAE_CONFIRM_LEN], peer_confirm[CEDAR_SAE_CONFIRM_LEN];
};

#ifdef ESP_PLATFORM
extern void cedar_ec_release(void);
#endif

static bool prepare_h2e(struct sae_data *exchange, const uint8_t local[6], const uint8_t peer[6],
                         const uint8_t *ssid, size_t ssid_len,
                         const uint8_t *password, size_t password_len)
{
    const int groups[] = { CEDAR_SAE_GROUP, 0 };
    struct sae_pt *pt = sae_derive_pt(groups, ssid, ssid_len, password, password_len, NULL, 0);
#ifdef ESP_PLATFORM
    cedar_ec_release();
#endif
    if (!pt) {
        return false;
    }
    int ret = sae_prepare_commit_pt(exchange, pt, local, peer, NULL, NULL);
    sae_deinit_pt(pt);
    return !ret;
}

static bool encode_commit(cedar_sae_t *s, const struct wpabuf *token)
{
    struct wpabuf out = { .buf = s->commit, .size = sizeof(s->commit) };
    if (sae_write_commit(&s->exchange, &out, token, NULL, 0)) {
        s->commit_len = 0;
        return false;
    }
    s->commit_len = wpabuf_len(&out);
    return true;
}

cedar_sae_t *cedar_sae_start(const uint8_t local[6], const uint8_t peer[6],
                             const uint8_t *ssid, size_t ssid_len,
                             const uint8_t *password, size_t password_len, bool h2e)
{
    if (!local || !peer || !memcmp(local, peer, 6) || !ssid || !ssid_len || ssid_len > 32 ||
        !password || !password_len || password_len > 63) {
        return NULL;
    }
    cedar_sae_t *s = calloc(1, sizeof(*s));
    if (!s || sae_set_group(&s->exchange, CEDAR_SAE_GROUP)) {
        cedar_sae_destroy(s);
        return NULL;
    }
    s->h2e = h2e;
    s->exchange.akmp = WPA_KEY_MGMT_SAE;
    bool ok = h2e ? prepare_h2e(&s->exchange, local, peer, ssid, ssid_len, password, password_len) :
                    !sae_prepare_commit(local, peer, password, password_len, &s->exchange);
    if (!ok || !encode_commit(s, NULL) || s->commit_len != CEDAR_SAE_COMMIT_LEN) {
        cedar_sae_destroy(s);
        return NULL;
    }
    s->exchange.state = SAE_COMMITTED;
    return s;
}

void cedar_sae_destroy(cedar_sae_t *s)
{
    if (s) {
        sae_clear_data(&s->exchange);
        forced_memzero(s, sizeof(*s));
        free(s);
    }
}

size_t cedar_sae_write(const cedar_sae_t *s, unsigned seq, uint8_t *body, size_t capacity)
{
    if (!s || !body || !s->commit_len || (seq != 1 && (seq != 2 || !s->committed))) {
        return 0;
    }
    size_t n = seq == 1 ? s->commit_len : sizeof(s->confirm);
    if (capacity < 6 + n) {
        return 0;
    }
    WPA_PUT_LE16(body, WLAN_AUTH_SAE);
    WPA_PUT_LE16(body + 2, seq);
    WPA_PUT_LE16(body + 4, seq == 1 && s->h2e ? WLAN_STATUS_SAE_HASH_TO_ELEMENT : 0);
    memcpy(body + 6, seq == 1 ? s->commit : s->confirm, n);
    return 6 + n;
}

bool cedar_sae_token(cedar_sae_t *s, const uint8_t *payload, size_t len)
{
    if (!s || s->committed || !payload || len < 3 || WPA_GET_LE16(payload) != CEDAR_SAE_GROUP) {
        return false;
    }
    payload += 2;
    len -= 2;
    if (s->h2e) {
        if (len < 4 || payload[0] != WLAN_EID_EXTENSION || payload[1] != len - 2 ||
            payload[2] != WLAN_EID_EXT_ANTI_CLOGGING_TOKEN) {
            return false;
        }
        payload += 3;
        len -= 3;
    }
    if (len > 254) {
        return false;
    }
    struct wpabuf token;
    wpabuf_set(&token, payload, len);
    return encode_commit(s, &token);
}

bool cedar_sae_commit(cedar_sae_t *s, const uint8_t *payload, size_t len)
{
    if (!s || !payload || len != sizeof(s->peer_commit) || WPA_GET_LE16(payload) != CEDAR_SAE_GROUP) {
        return false;
    }
    if (s->committed) {
        return !memcmp(s->peer_commit, payload, len);
    }
    int groups[] = { CEDAR_SAE_GROUP, 0 };
    struct wpabuf out = { .buf = s->confirm, .size = sizeof(s->confirm) };
    struct sae_data *e = &s->exchange;
    if (sae_parse_commit(e, payload, len, NULL, NULL, groups, s->h2e, NULL) ||
        sae_process_commit(e) || e->pmk_len != sizeof(s->keys.pmk) ||
        sae_write_confirm(e, &out) || wpabuf_len(&out) != sizeof(s->confirm)) {
        return false;
    }
    memcpy(s->peer_commit, payload, len);
    s->committed = true;
    e->state = SAE_CONFIRMED;
    return true;
}

bool cedar_sae_confirm(cedar_sae_t *s, const uint8_t *payload, size_t len)
{
    if (!s || !s->committed || !payload || len != sizeof(s->peer_confirm)) {
        return false;
    }
    if (s->accepted) {
        return !os_memcmp_const(s->peer_confirm, payload, len);
    }
    if (sae_check_confirm(&s->exchange, payload, len, NULL)) {
        return false;
    }
    memcpy(s->peer_confirm, payload, len);
    memcpy(s->keys.pmk, s->exchange.pmk, sizeof(s->keys.pmk));
    memcpy(s->keys.pmkid, s->exchange.pmkid, sizeof(s->keys.pmkid));
    s->accepted = true;
    sae_clear_data(&s->exchange);
    return true;
}

const cedar_sae_keys_t *cedar_sae_keys(const cedar_sae_t *s)
{
    return s && s->accepted ? &s->keys : NULL;
}
