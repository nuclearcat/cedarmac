// SPDX-License-Identifier: MIT
// Local hostapd authenticator and CedarMAC station. No sockets or radio here.
#include "includes.h"
#include "common.h"
#include "eloop.h"
#include "ap/wpa_auth.h"
#include "station.h"
#include "tx_control.h"
#include "private.h"
#include "vectors.h"
#include "ht_ies.h"
#include <assert.h>
#include <time.h>

wmac_t test_mac;
static const uint8_t ap[] = {2, 10, 11, 12, 13, 14};
static const uint8_t client[] = {2, 1, 2, 3, 4, 5};
static const uint8_t group[] = {255, 255, 255, 255, 255, 255};
static const uint8_t pmk[32] = {3, 5, 7, 11, 13, 17};
static struct wpa_state_machine *peer;
static personal_t authenticator;
static unsigned current_gtk;
static uint8_t from_ap[STA_MAX_TX], from_client[STA_MAX_TX];
static size_t from_ap_len, from_client_len;
static bool authorized, ap_encrypt;
static unsigned sent;

static void auth_event(void *arg, const uint8_t *addr, wpa_eapol_variable var, int value)
{
    if (var == WPA_EAPOL_authorized) {
        authorized = value;
    }
}

static const uint8_t *get_psk(void *arg, const uint8_t *addr, const uint8_t *p2p,
                              const uint8_t *prev, size_t *len, int *vlan)
{
    assert(!memcmp(addr, client, 6));
    if (len) {
        *len = sizeof(pmk);
    }
    return prev ? NULL : pmk;
}

static int install(void *arg, int vlan, enum wpa_alg alg, const uint8_t *addr, int idx,
                   uint8_t *key, size_t len, enum key_flag flags)
{
    if (flags == KEY_FLAG_PAIRWISE_NEXT) {
        return -1; // Defer installation until the handshake completes.
    }
    if (alg == WPA_ALG_NONE) {
        return 0;
    }
    struct temporal_key *slot;
    if (flags == KEY_FLAG_PAIRWISE_RX_TX) {
        assert(idx == 0 && !memcmp(addr, client, 6));
        slot = &authenticator.ptk;
    } else {
        assert(flags == KEY_FLAG_GROUP_TX_DEFAULT && !memcmp(addr, group, 6));
        assert(idx >= 0 && idx < WMAC_GROUP_KEYS);
        current_gtk = idx;
        slot = &authenticator.gtk[idx];
    }
    assert((alg == WPA_ALG_TKIP && len == 32) || (alg == WPA_ALG_CCMP && len == 16));
    *slot = (struct temporal_key){.alg = alg};
    memcpy(slot->material, key, len);
    return 0;
}

static int send_to_client(void *arg, const uint8_t *addr, const uint8_t *data, size_t len,
                          int encrypt)
{
    assert(!memcmp(addr, client, 6));
    assert(!from_ap_len && len < sizeof(from_ap));
    memcpy(from_ap, data, len);
    from_ap_len = len;
    ap_encrypt = encrypt;
    return 0;
}

static int each_sta(void *arg, int (*visit)(struct wpa_state_machine *, void *), void *ctx)
{
    return peer ? visit(peer, ctx) : 0;
}

static bool send_to_ap(const uint8_t *data, size_t len)
{
    assert(!from_client_len && len <= sizeof(from_client));
    if (data[0] == 0x40) {
        assert(len > 26 && !memcmp(data + 4, group, 6) && !memcmp(data + 10, client, 6));
        assert(!data[24] && (!data[25] || (data[25] == 3 && !memcmp(data + 26, "lab", 3))));
        return true;
    }
    memcpy(from_client, data, len);
    from_client_len = len;
    ++sent;
    return true;
}

static void header(uint8_t *f, uint8_t type, const uint8_t *ra)
{
    f[0] = type;
    memcpy(f + 4, ra, 6);
    memcpy(f + 10, ap, 6);
    memcpy(f + 16, ap, 6);
}

static int64_t now;
static sta_ethernet_t delivered;
static void capture(sta_ethernet_t packet)
{
    assert(!delivered.bytes);
    delivered = packet;
}

static sta_event_t receive(station_t *sta, uint8_t *frame, size_t length)
{
    sta_event_t event = sta_receive(sta, frame, length + STA_FCS, ++now);
    if (event == STA_DATA) {
        assert(delivered.len >= 14);
        free(delivered.bytes);
        delivered.bytes = NULL;
    }
    return event;
}

#ifdef CONFIG_CEDARMAC_WDS
static unsigned wired_count;

static void wired_reply(void *arg, const uint8_t *frame, size_t len)
{
    unsigned *count = arg;
    assert(len == STA_MAX_ETHERNET && !memcmp(frame + 6, ap, 6));
    assert(frame[12] == 8 && !frame[13]);
    for (unsigned i = 0; i < 1500; ++i) {
        assert(frame[14 + i] == (uint8_t)i);
    }
    ++*count;
}

static const cedarmac_wds_config_t bridge = {
    .count = 1, .clients = {{2, 9, 10, 22, 0, 6}}, .receive = wired_reply, .arg = &wired_count,
};
#endif

static void join(station_t *sta, struct wpa_authenticator *auth, personal_mode_t mode,
                 const uint8_t station_key[32], sta_scan_mode_t scan_mode)
{
    bool active = scan_mode != STA_SCAN_PASSIVE;
    uint8_t channel = active ? 6 : 13;
    uint8_t ht_tags[sizeof(ht_ies)];
    memcpy(ht_tags, ht_ies, sizeof(ht_tags));
    ht_tags[30] = channel;
    assert(sta_init(sta, client, "lab", channel));
    sta->scan_mode = scan_mode;
    sta->listen_interval = 3;
    sta->ht_enabled = true;
    sta->deliver = capture;
#ifdef CONFIG_CEDARMAC_WDS
    if (scan_mode == STA_SCAN_DIRECTED) {
        sta->wds = &bridge;
    }
#endif
    assert(sta_secure(sta, mode, station_key, send_to_ap));
    assert(sta_tick(sta, now) == STA_TUNE && sta->channel == channel);
    assert(sta_probe(sta, now) == active);
    uint8_t offer[512] = {0};
    header(offer, active ? 0x50 : 0x80, active ? client : group);
    offer[32] = 100;
    offer[34] = 1;
    const uint8_t tags[] = {0, 3, 'l', 'a', 'b', 1, 1, 0x82, 3, 1, channel};
    size_t fixed = 36 + sizeof(tags);
    memcpy(offer + 36, tags, sizeof(tags));
    assert(receive(sta, offer, fixed) == STA_INCOMPATIBLE);
    offer[34] |= 0x10;
    size_t n;
    const uint8_t *ie = wpa_auth_get_wpa_ie(auth, &n);
    assert(ie && n <= sizeof(offer) - fixed);
    memcpy(offer + fixed, ie, n);
    station_t other;
    assert(sta_init(&other, client, "lab", channel));
    other.scan_mode = scan_mode;
    assert(sta_secure(&other, mode == PERSONAL_WPA ? PERSONAL_WPA2 : PERSONAL_WPA,
                      pmk, send_to_ap));
    assert(sta_tick(&other, now) == STA_TUNE);
    assert(sta_probe(&other, now) == active);
    assert(receive(&other, offer, fixed + n) == STA_INCOMPATIBLE);
    assert(other.phase == STA_SCANNING);
    sta_deinit(&other);
    assert(receive(sta, offer, fixed + n - 1) == STA_IDLE);
    assert(fixed + n + sizeof(ht_tags) <= sizeof(offer));
    memcpy(offer + fixed + n, ht_tags, sizeof(ht_tags));
    assert(receive(sta, offer, fixed + n + sizeof(ht_tags)) == STA_FOUND);
    assert(sta->joined_by_probe == active);
    bool ht = mode == PERSONAL_WPA2 && sta->security->pairwise == WPA_CIPHER_CCMP;
    assert(!!sta->ht.mcs == ht);
    uint8_t frame[STA_MAX_TX] = {0};
    header(frame, 0xb0, client);
    frame[26] = 2;
    assert(sta_tick(sta, now) == STA_SEND_REQUEST);
    assert(receive(sta, frame, 30) == STA_IDLE);
    assert(sta_tick(sta, now) == STA_SEND_REQUEST);
    size_t request = sta_request(sta, frame);
    assert(request > 49 + STA_FCS && (frame[24] & 0x10));
    assert(frame[26] == 3 && frame[27] == 0);
    size_t security_len = request - 49 - STA_FCS - (ht ? HT_REQUEST_LEN : 0);
    assert(security_len == 2u + frame[50]);
    uint8_t copy[256] = {0};
    assert(security_len <= sizeof(copy));
    assert(!personal_assoc_ie(sta->security, copy, security_len - 1));
    assert(!copy[0]);
    assert(personal_assoc_ie(sta->security, copy, security_len) == security_len);
    assert(!memcmp(copy, frame + 49, security_len));
    assert(wpa_validate_wpa_ie(auth, peer, 2407 + 5 * channel, frame + 49, security_len,
                               NULL, 0, NULL, 0, NULL, 0, NULL, false) == WPA_IE_OK);
    memset(frame, 0, sizeof(frame));
    header(frame, 0x10, client);
    memcpy(frame + 30, ht_tags, sizeof(ht_tags));
    assert(receive(sta, frame, 30 + sizeof(ht_tags)) == STA_HANDSHAKE);
    assert(!!sta->ht.mcs == ht);
    assert(!personal_ready(sta->security));
    uint8_t eth[64] = {0};
    memcpy(eth + 6, client, 6);
    assert(!sta_encapsulate(sta, eth, sizeof(eth), frame));
    assert(wpa_auth_sta_associated(auth, peer) == 0);
}

// Both authenticator and supplicant run synchronously. Only a single
// EAPOL-Key request or response is pending per turn in this test.
static void exchange(station_t *sta, struct wpa_authenticator *auth)
{
    unsigned turns = 0;
    do {
        personal_poll();
        assert(++turns < 8);
        if (from_ap_len) {
            uint8_t frame[STA_MAX_TX] = {0};
            header(frame, 8, client);
            frame[1] = 2;
            memcpy(frame + 24, "\xaa\xaa\x03\x00\x00\x00\x88\x8e", 8);
            memcpy(frame + 32, from_ap, from_ap_len);
            size_t n = 32 + from_ap_len;
            from_ap_len = 0;
            if (ap_encrypt) {
                n = personal_encrypt(&authenticator, frame, n, sizeof(frame) - STA_FCS);
                assert(n && frame[1] == 0x42);
            } else if (sent == 1) {
                // A damaged message 3 cannot install keys. Its authentic
                // retransmission must still be able to finish the handshake.
                frame[n - 1] ^= 1;
                assert(receive(sta, frame, n) == STA_IDLE);
                assert(!from_client_len && !personal_has_ptk(sta->security));
                assert(sta->phase == STA_SECURING && !personal_ready(sta->security));
                frame[n - 1] ^= 1;
            }
            sta_event_t event = receive(sta, frame, n);
            assert(event == STA_IDLE || event == STA_CONNECTED);
        }
        if (from_client_len) {
            assert(from_client[0] == 8); // EAPOL uses legacy framing even on HT links
            assert(from_client_len > 36);
            assert(!memcmp(from_client + 4, ap, 6) && !memcmp(from_client + 10, client, 6));
            uint8_t data[STA_MAX_TX];
            size_t n = from_client_len - STA_FCS;
            from_client_len = 0;
            if (from_client[1] == 0x41) {
                assert(!tx_clear_key_reply(from_client, n + STA_FCS));
                const uint8_t *llc = personal_decrypt(&authenticator, from_client, 24, &n, now, 0);
                assert(llc && n > 8 && llc[6] == 0x88 && llc[7] == 0x8e);
                n -= 8;
                memcpy(data, llc + 8, n);
            } else {
                assert(from_client[1] == 1 && from_client[30] == 0x88 && from_client[31] == 0x8e);
                assert(tx_clear_key_reply(from_client, n + STA_FCS));
                // Lose the first transmission. Only the MAC retry, with
                // its original sequence and key payload, reaches hostapd.
                tx_sequences_t seq = {.legacy = 1023};
                tx_sequence(from_client, &seq, 0);
                uint8_t original[STA_MAX_TX];
                memcpy(original, from_client, n);
                assert(tx_result(0x5000, false, 0, TX_RETRY_LIMIT,
                                 sta->tx_epoch, sta->tx_epoch) == TX_RETRY);
                tx_sequence(from_client, &seq, 1);
                original[1] |= 8;
                assert(seq.legacy == 1024 && !memcmp(from_client, original, n));
                n -= 32;
                memcpy(data, from_client + 32, n);
            }
            wpa_receive(auth, peer, data, n);
        }
        personal_poll();
    } while (from_client_len || from_ap_len);
}

static void check_key(const struct temporal_key *ap_key, const struct temporal_key *sta_key)
{
    assert(ap_key->alg != WPA_ALG_NONE && ap_key->alg == sta_key->alg);
    assert(!memcmp(ap_key->material, sta_key->material, 16));
    if (ap_key->alg == WPA_ALG_TKIP) {
        assert(!memcmp(ap_key->material + 16, sta_key->material + 24, 8));
        assert(!memcmp(ap_key->material + 24, sta_key->material + 16, 8));
    }
}

static void protected_data(station_t *sta)
{
    uint8_t frame[STA_MAX_TX] = {0};
    header(frame, 8, client);
    frame[1] = 2;
    memcpy(frame + 24, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8);
    for (size_t i = 0; i < 1500; ++i) {
        frame[32 + i] = i;
    }
    assert(receive(sta, frame, 1532) == STA_IDLE); // clear data
    size_t n = personal_encrypt(&authenticator, frame, 1532, sizeof(frame) - STA_FCS);
    assert(n && (frame[1] & 0x40));
    frame[n - 1] ^= 1;
    assert(receive(sta, frame, n) == STA_IDLE);
    frame[n - 1] ^= 1;
    assert(sta_receive(sta, frame, n + STA_FCS, ++now) == STA_DATA);
    sta_ethernet_t eth = delivered;
    delivered.bytes = NULL;
    assert(eth.len == STA_MAX_ETHERNET && !memcmp(eth.bytes, client, 6));
    assert(!memcmp(eth.bytes + 6, ap, 6) && eth.bytes[12] == 8 && !eth.bytes[13]);
    assert(receive(sta, frame, n) == STA_IDLE); // same PN, no retry bit
    for (size_t i = 0; i < 1500; ++i) {
        assert(eth.bytes[14 + i] == (uint8_t)i);
    }
    memcpy(eth.bytes, ap, 6);
    memcpy(eth.bytes + 6, client, 6);
    size_t hdr = sta->ht.mcs ? 26 : 24;
    unsigned control = 0x41;
#ifdef CONFIG_CEDARMAC_WDS
    if (sta->wds) {
        memcpy(eth.bytes + 6, bridge.clients[0], 6);
        hdr += 6;
        control |= 2;
    }
#endif
    n = sta_encapsulate(sta, eth.bytes, eth.len, frame);
    assert(n && n <= STA_MAX_TX && frame[1] == control);
    assert(frame[0] == (sta->ht.mcs ? 0x88 : 0x08));
    // Simulate a missed ACK. The authenticator must accept the retried
    // protected MPDU once, with its original sequence and packet numbers.
    tx_sequences_t sequence = {.legacy = 123};
    sequence.qos[0] = 123;
    uint64_t pn = sta->security->ptk.tx_pn;
    tx_sequence(frame, &sequence, 0);
    tx_sequence(frame, &sequence, 1);
    assert((sta->ht.mcs ? sequence.qos[0] : sequence.legacy) == 124);
    assert(frame[1] == (control | 8) && sta->security->ptk.tx_pn == pn);
    n -= STA_FCS;
    size_t retry_len = n;
    const uint8_t *llc = personal_decrypt(&authenticator, frame, hdr, &n, now, 0);
    assert(llc && n == MAX_LLC && !memcmp(llc + 6, eth.bytes + 12, eth.len - 12));
    assert(!personal_decrypt(&authenticator, frame, hdr, &retry_len, now, 0));
#ifdef CONFIG_CEDARMAC_WDS
    if (sta->wds) {
        assert(hdr == 32 && !memcmp(frame + 24, bridge.clients[0], 6));
        unsigned before = wired_count;
        memset(frame, 0, sizeof(frame));
        header(frame, 0x88, client);
        frame[1] = 3;
        memcpy(frame + 16, bridge.clients[0], 6);
        memcpy(frame + 24, ap, 6);
        frame[30] = 5;
        memcpy(frame + 32, llc, MAX_LLC);
        n = personal_encrypt(&authenticator, frame, hdr + MAX_LLC, sizeof(frame) - STA_FCS);
        assert(n == STA_MAX_TX - STA_FCS);
        assert(personal_check_qos(sta->security, frame, n, 0));
        assert(sta_receive(sta, frame, n + STA_FCS, ++now) == STA_DATA);
        assert(sta_receive(sta, frame, n + STA_FCS, ++now) == STA_IDLE);
        assert(wired_count == before + 1 && !delivered.bytes);
    }
#endif
    free(eth.bytes);
}

static void tkip_countermeasures(station_t *sta)
{
    // Mismatched Michael keys yield valid ICVs but invalid MSDU MICs.
    // Only the second failure within a minute should stop the connection.
    authenticator.ptk.material[16] ^= 1;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t frame[STA_MAX_TX] = {0};
        header(frame, 8, client);
        frame[1] = 2;
        memcpy(frame + 24, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8);
        size_t n = personal_encrypt(&authenticator, frame, 64, sizeof(frame) - STA_FCS);
        assert(n && receive(sta, frame, n) == STA_IDLE);
        assert(from_client_len && from_client[1] == 0x41); // encrypted error report
        from_client_len = 0;
        assert(personal_failed(sta->security) == (i == 1));
    }
    sta_set_scan_sleep(sta, true);
    assert(sta_tick(sta, now) == STA_KEY_FAILED && sta->phase == STA_SCAN_WAIT);
    assert(sta->retry_after_ms == now + 60000 && sta->deadline_ms == sta->retry_after_ms);
    assert(sta_tick(sta, now + 59999) == STA_IDLE && !sta->channel);
    assert(sta_tick(sta, now + 60000) == STA_TUNE);
    puts("PASS  TKIP Michael failure reports and 60 s delay beyond the scan backoff cap");
}

static void handshake(personal_mode_t mode, int cipher, int group_cipher, sta_scan_mode_t scan_mode)
{
    station_t sta;
    struct wpa_auth_config conf = {
        .wpa = mode == PERSONAL_WPA2 ? WPA_PROTO_RSN : WPA_PROTO_WPA,
        .wpa_key_mgmt = WPA_KEY_MGMT_PSK, .wpa_group = group_cipher,
        .wpa_pairwise = cipher, .rsn_pairwise = cipher, .eapol_version = 2,
        .wpa_group_update_count = 4, .wpa_pairwise_update_count = 4,
    };
    const struct wpa_auth_callbacks callbacks = {
        .set_eapol = auth_event, .get_psk = get_psk, .set_key = install,
        .send_eapol = send_to_client, .for_each_sta = each_sta,
    };
    sent = 0;
    authorized = false;
    memset(&authenticator, 0, sizeof(authenticator));
    struct wpa_authenticator *auth = wpa_init(ap, &conf, &callbacks, NULL);
    assert(auth && wpa_init_keys(auth) == 0);
    peer = wpa_auth_sta_init(auth, client, NULL);
    assert(peer);
#ifdef CONFIG_CEDARMAC_WDS
    if (cipher == WPA_CIPHER_TKIP || group_cipher == WPA_CIPHER_TKIP || mode == PERSONAL_WPA) {
        size_t n;
        const uint8_t *ie = wpa_auth_get_wpa_ie(auth, &n);
        assert(ie && n >= 2);
        personal_ies_t offer = {.rsn = ie[0] == 48 ? ie : NULL, .wpa = ie[0] == 221 ? ie : NULL};
        assert(sta_init(&sta, client, "lab", 1));
        sta.wds = &bridge;
        assert(sta_secure(&sta, mode, pmk, send_to_ap));
        assert(!personal_compatible(sta.security, &offer));
        sta_deinit(&sta);
    }
#endif
    join(&sta, auth, mode, (const uint8_t[32]){1}, scan_mode);
    bool sleep = scan_mode != STA_SCAN_PASSIVE;
    sta_set_scan_sleep(&sta, sleep);
    exchange(&sta, auth);
    assert(!authorized && !personal_ready(sta.security) && !personal_has_ptk(sta.security));
    assert(!wmac_has_pairwise_key(&test_mac));
    assert(sta_tick(&sta, now + 12001) == STA_KEY_FAILED);
    assert(sta.phase == (sleep ? STA_SCAN_WAIT : STA_SCANNING));
    assert(sta.retry_after_ms == now + 17001);
    if (sleep) {
        assert(sta.deadline_ms == sta.retry_after_ms);
        assert(sta_tick(&sta, now + 17000) == STA_IDLE);
        assert(sta_tick(&sta, now + 17001) == STA_TUNE);
    }
    sta_deinit(&sta);
    wpa_auth_sta_deinit(peer);
    peer = wpa_auth_sta_init(auth, client, NULL);
    assert(peer);
    sent = 0;
    join(&sta, auth, mode, pmk, scan_mode);
    exchange(&sta, auth);
    assert(authorized && personal_ready(sta.security) && sta.phase == STA_ASSOCIATED);
    assert(wmac_has_pairwise_key(&test_mac));
    assert(sent == (mode == PERSONAL_WPA2 ? 2 : 3));
    check_key(&authenticator.ptk, &sta.security->ptk);
    check_key(&authenticator.gtk[current_gtk], &sta.security->gtk[current_gtk]);
    protected_data(&sta);
    unsigned old_gtk = current_gtk, before = sent;
    uint64_t tx_pn = sta.security->ptk.tx_pn;
    uint32_t pending = sta.tx_epoch;
    assert(wpa_auth_rekey_gtk(auth) == 0);
    exchange(&sta, auth);
    assert(tx_result(0x5000, false, 0, TX_RETRY_LIMIT, pending, sta.tx_epoch) == TX_FAILED);
    assert(sent == before + 1 && current_gtk != old_gtk);
    assert(authorized && personal_ready(sta.security) && sta.security->ptk.tx_pn == tx_pn + 1);
    assert(wmac_has_pairwise_key(&test_mac));
    check_key(&authenticator.gtk[current_gtk], &sta.security->gtk[current_gtk]);
    uint8_t old_key[16];
    memcpy(old_key, sta.security->ptk.material, sizeof(old_key));
    pending = sta.tx_epoch;
    assert(wpa_auth_rekey_ptk(auth, peer) == 0);
    exchange(&sta, auth);
    assert(tx_result(0x5000, false, 0, TX_RETRY_LIMIT, pending, sta.tx_epoch) == TX_FAILED);
    assert(authorized && personal_ready(sta.security));
    check_key(&authenticator.ptk, &sta.security->ptk);
    assert(memcmp(old_key, sta.security->ptk.material, sizeof(old_key)));
    assert(wmac_has_pairwise_key(&test_mac));
    protected_data(&sta);
    printf("PASS  hostapd %s-PSK %s, group %s, %s, handshake and key renewal\n",
           mode == PERSONAL_WPA2 ? "WPA2" : "WPA",
           personal_cipher(sta.security, false), personal_cipher(sta.security, true),
           scan_mode == STA_SCAN_DIRECTED ? "directed probe" :
           scan_mode == STA_SCAN_ACTIVE ? "wildcard probe" : "beacon");
    if (cipher == WPA_CIPHER_TKIP) {
        tkip_countermeasures(&sta);
    } else {
        assert(sta_tick(&sta, now + 10001) == STA_DISCONNECTED);
    }
    assert(!personal_ready(sta.security) && !personal_has_ptk(sta.security));
    assert(!wmac_has_pairwise_key(&test_mac));
    sta_deinit(&sta);
    wpa_auth_sta_deinit(peer);
    peer = NULL;
    wpa_deinit(auth);
}

static void protected_vectors(void)
{
    personal_t p = {0};
    p.ptk.alg = WPA_ALG_TKIP;
    memcpy(p.ptk.material, tkip_key, sizeof(tkip_key));
    p.gtk[2].alg = WPA_ALG_CCMP;
    memcpy(p.gtk[2].material, ccmp_key, sizeof(ccmp_key));
    uint8_t frame[STA_MAX_TX];
    for (int tkip = 0; tkip <= 1; ++tkip) {
        const uint8_t *wire = tkip ? tkip_encrypted : ccmp_encrypted;
        const uint8_t *plain = tkip ? tkip_plaintext : ccmp_plaintext;
        size_t hdr = tkip ? 24 : 26;
        size_t len = tkip ? sizeof(tkip_encrypted) : sizeof(ccmp_encrypted);
        size_t expected = (tkip ? sizeof(tkip_plaintext) : sizeof(ccmp_plaintext)) - hdr;
        memcpy(frame, wire, len);
        frame[len - 1] ^= 1;
        size_t n = len;
        assert(!personal_decrypt(&p, frame, hdr, &n, now, 0));
        n = len;
        const uint8_t *decoded = personal_decrypt(&p, wire, hdr, &n, now, 0);
        assert(decoded && n == expected && !memcmp(decoded, plain + hdr, n));
        n = len;
        assert(!personal_decrypt(&p, wire, hdr, &n, now, 0)); // replay

        // Hardware returns the IV and cleartext, with Michael still present for TKIP.
        size_t stripped = tkip ? 4 : 8;
        memcpy(frame, wire, hdr + 8);
        memcpy(frame + hdr + 8, decoded, expected + (tkip ? 8 : 0));
        struct temporal_key *key = tkip ? &p.ptk : &p.gtk[2];
        memset(key->rx_pn, 0, sizeof(key->rx_pn));
        n = len - stripped;
        assert(!personal_decrypt(&p, frame, hdr, &n, now, 12 - stripped));
        n = len - stripped;
        decoded = personal_decrypt(&p, frame, hdr, &n, now, stripped);
        assert(decoded && n == expected && !memcmp(decoded, plain + hdr, n));
        n = len - stripped;
        assert(!personal_decrypt(&p, frame, hdr, &n, now, stripped));
    }
    // Translate FromDS to ToDS, retaining the vector's transmitter, DA and SA.
    memcpy(frame, tkip_plaintext, sizeof(tkip_plaintext));
    frame[1] = 1;
    memcpy(frame + 16, tkip_plaintext + 4, 6);
    assert(personal_encrypt(&p, frame, sizeof(tkip_plaintext), sizeof(frame)) == sizeof(tkip_encrypted));
    assert(!memcmp(frame + 24, tkip_encrypted + 24, sizeof(tkip_encrypted) - 24));
    puts("PASS  IEEE CCMP and TKIP vectors, integrity, replay and DMA lengths");
}

static void qos_ccmp(void)
{
    personal_t p = {0};
    p.ptk.alg = WPA_ALG_CCMP;
    for (unsigned i = 0; i < 16; ++i) {
        p.ptk.material[i] = i;
    }
    uint8_t f[STA_MAX_TX] = {0x88, 1};
    memcpy(f + 4, ap, 6);
    memcpy(f + 10, client, 6);
    memcpy(f + 16, ap, 6);
    f[24] = 5;
    memcpy(f + 26, "\xaa\xaa\x03\0\0\0\x08\0\1\2\3\4", 12);
    assert(!personal_encrypt(&p, f, 33, sizeof(f)));
    assert(!personal_encrypt(&p, f, 38, 53));
    f[24] |= 0x80;
    assert(!personal_encrypt(&p, f, 38, sizeof(f)));
    f[24] = 5;
    assert(!p.ptk.tx_pn);
    size_t n = personal_encrypt(&p, f, 38, sizeof(f));
    // Independent AES-CCM reference (Python cryptography AESCCM, tag length 8,
    // nonce 05 || client || 000000000001, 24-byte AAD ending 00000500).
    static const uint8_t expected[] = {
        1, 0, 0, 0x20, 0, 0, 0, 0,
        0xc5, 0x2a, 0xa8, 0x13, 0x9b, 0x8d, 0xcd, 0x2d, 0x53, 0x16, 0x13, 0x9f,
        0x2c, 0xec, 0xe3, 0xb8, 0x81, 0xd9, 0x33, 0x6d,
    };
    assert(n == 54 && !memcmp(f + 26, expected, sizeof(expected)));
    f[24] = 4;
    assert(!personal_decrypt(&p, f, 26, &n, now, 0));
    f[24] = 5;
    f[1] |= 8;
    assert(personal_decrypt(&p, f, 26, &n, now, 0) && n == 12);
    assert(!p.ptk.rx_pn[4] && p.ptk.rx_pn[5] == 1 && !p.ptk.rx_pn[16]);
    puts("PASS  QoS CCMP nonce, header, integrity and per-TID replay counters");
}

#ifdef CONFIG_CEDARMAC_WDS
static void wds_ccmp(void)
{
    // Independent Python AESCCM references, eight-byte tag, PN 1.
    // AAD is FC, A1/A2/A3, fragment, A4, then the optional masked QoS.
    static const uint8_t expected[][20] = {
        {0x2a, 0x1b, 0x72, 0x8d, 0x53, 0xf5, 0x14, 0xbe, 0xfe, 0x46,
         0x8f, 0x63, 0xa6, 0xb2, 0xa0, 0xa6, 0x58, 0xf9, 0x92, 0xc1},
        {0xc5, 0x2a, 0xa8, 0x13, 0x9b, 0x8d, 0xcd, 0x2d, 0x53, 0x16,
         0x13, 0x9f, 0xaa, 0x59, 0x61, 0x74, 0x2c, 0xc7, 0xf7, 0xab},
    };
    for (unsigned qos = 0; qos < 2; ++qos) {
        personal_t p = {0};
        p.ptk.alg = WPA_ALG_CCMP;
        for (unsigned i = 0; i < 16; ++i) {
            p.ptk.material[i] = i;
        }
        size_t hdr = 30 + 2 * qos;
        uint8_t f[64] = {qos ? 0x88 : 8, 3};
        memcpy(f + 4, ap, 6);
        memcpy(f + 10, client, 6);
        memcpy(f + 16, ap, 6);
        memcpy(f + 24, bridge.clients[0], 6);
        f[30] = 5;
        memcpy(f + hdr, "\xaa\xaa\x03\0\0\0\x08\0\1\2\3\4", 12);
        size_t n = personal_encrypt(&p, f, hdr + 12, sizeof(f));
        assert(n == hdr + 28 && !memcmp(f + hdr + 8, expected[qos], 20));
        assert(!personal_decrypt(&p, f, hdr - 6, &n, now, 0));
        f[29] ^= 1;
        assert(!personal_decrypt(&p, f, hdr, &n, now, 0));
        f[29] ^= 1;
        assert(personal_decrypt(&p, f, hdr, &n, now, 0) && n == 12);
        assert(p.ptk.rx_pn[qos ? 5 : 16] == 1);
    }
    puts("PASS  Four-address CCMP matches both independent reference frames including address 4");
}
#endif

static void saved_profiles(void)
{
    const uint8_t other[32] = {4};
    sta_network_t list[] = {
        {"priority", 6, PERSONAL_WPA2, pmk},
        {"lab", 13, PERSONAL_WPA, other},
        {"third", 1, PERSONAL_WPA2, pmk},
    };
    station_t s;
    assert(sta_init(&s, client, "priority", 6));
    s.submit = send_to_ap;
    s.strongest = true;
    sta_set_scan_sleep(&s, true);
    assert(!sta_saved(&s, list, 0, false, false));
    assert(!sta_saved(&s, list, STA_MAX_NETWORKS + 1, false, false));
    assert(!sta_saved(&s, list, 3, false, true)); // A shared AP cannot use 13
    list[1].ssid = list[2].ssid;
    assert(!sta_saved(&s, list, 3, false, false));
    list[1].ssid = "lab";
    assert(!s.security && !s.networks.count);
    assert(sta_saved(&s, list, 3, false, false));
    assert(sta_tick(&s, 0) == STA_TUNE && s.channel == 6);
    assert(!sta_saved(&s, list, 2, false, false));
    sta_rank(&s.candidates, ap, 6, -45);
    assert(sta_tick(&s, 350) == STA_TUNE && s.candidates.confirming);
    assert(sta_tick(&s, 700) == STA_TUNE && s.channel == 13);
    assert(s.networks.index == 1 && !s.candidates.count && !s.candidates.confirming);
    assert(s.ssid_len == 3 && !memcmp(s.ssid, "lab", 3) && !s.ssid[3]);
    assert(s.security->mode == PERSONAL_WPA && !memcmp(s.security->pmk, other, 32));
    assert(sta_tick(&s, 1050) == STA_TUNE && s.channel == 1);
    assert(s.security->mode == PERSONAL_WPA2 && !memcmp(s.security->pmk, pmk, 32));
    assert(sta_tick(&s, 1400) == STA_IDLE && s.phase == STA_SCAN_WAIT);
    assert(s.deadline_ms == 2400 && !s.networks.index && !s.networks.tried);
    assert(sta_tick(&s, 2400) == STA_TUNE && s.channel == 6);
    assert(sta_tick(&s, 2750) == STA_TUNE && s.channel == 13);
    // A failed join clears session keys and still respects the security deadline.
    s.phase = STA_SECURING;
    s.security->blocked_until = 64000;
    s.security->ptk.alg = WPA_ALG_CCMP;
    assert(sta_tick(&s, s.deadline_ms) == STA_KEY_FAILED);
    assert(s.networks.index == 2 && !s.security->ptk.alg && s.tx_epoch == 1);
    assert(s.phase == STA_SCAN_WAIT && s.deadline_ms == 64000);
    assert(sta_tick(&s, 63999) == STA_IDLE && sta_tick(&s, 64000) == STA_TUNE && s.channel == 1);
    assert(sta_tick(&s, 64350) == STA_IDLE && s.scan_backoff_ms == 2000);
    sta_deinit(&s);
    puts("PASS  Saved profile priority, bounded backoff, fresh credentials and TKIP delay");

    assert(sta_init(&s, client, "priority", 6));
    s.submit = send_to_ap;
    assert(sta_saved(&s, list, 3, true, true));
    for (int i = 0; i < 11; ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel <= 11 && !s.networks.index);
    }
    assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.networks.index == 1 && s.channel == 1);
    assert(sta_share_channel(&s, 1));
    s.phase = STA_ASSOCIATED;
    s.networks.tried = 0;
    assert(sta_tick(&s, s.deadline_ms) == STA_DISCONNECTED);
    const uint8_t expected[] = {1, 0, 2, 0, 1};
    for (unsigned i = 0; i < sizeof(expected); ++i) {
        assert(sta_tick(&s, s.deadline_ms) == STA_TUNE && s.channel == 1);
        assert(s.networks.index == expected[i] && s.next_channel == 1 && !s.scan_fallback);
    }
    sta_deinit(&s);
    puts("PASS  Saved profile recovery retries the current network first and honors APSTA channel lock");
}

static void management_integrity(void)
{
    // Independent fixtures from OpenSSL AESCCM(tag_length=8) and AES-CMAC.
    struct temporal_key tk = { .alg = WPA_ALG_CCMP };
    for (unsigned i = 0; i < 16; i++) {
        tk.material[i] = i;
    }
    struct cipher_buffer work;
    uint8_t query[44] = { 0xd0, [24] = 8, 0, 2, 4 };
    memcpy(query + 4, client, 6);
    memcpy(query + 10, ap, 6);
    memcpy(query + 16, ap, 6);
    const uint8_t encrypted[] = {
        0xae, 0x66, 0x71, 0x37, 0x7a, 0x27, 0xe2, 0x78, 0x49, 0x06, 0x09, 0xc0,
    };
    assert(!ccmp_encrypt(&work, &tk, 0, query, 24, 28, 43));
    size_t len = ccmp_encrypt(&work, &tk, 0, query, 24, 28, sizeof(query));
    assert(len == 44 && !memcmp(query + 32, encrypted, sizeof(encrypted)));
    tk.rx_pn[16] = 42;
    query[0] = 0xc0;
    assert(!ccmp_open_mgmt(&work, &tk, query, &len, 0) && !tk.rx_pn[17]);
    query[0] = 0xd0;
    query[1] |= 8;
    const uint8_t *opened = ccmp_open_mgmt(&work, &tk, query, &len, 0);
    assert(opened && len == 28 && !memcmp(opened + 24, "\x08\0\x02\x04", 4));
    assert(tk.rx_pn[17] == 1 && tk.rx_pn[16] == 42);
    len = sizeof(query);
    assert(!ccmp_open_mgmt(&work, &tk, query, &len, 0));
    assert(!ccmp_open_mgmt(&work, &tk, query, &len, 4));

    struct integrity_key keys[2] = {0};
    uint8_t seq[6] = {2};
    uint8_t broadcast[] = {
        0xa0, 0x38, [24] = 8, 0, 76, 16, 4, 0, 3, 0, 0, 0, 0, 0,
        0x01, 0xc3, 0x89, 0x7e, 0xb9, 0x88, 0x0e, 0x6f,
    };
    memcpy(broadcast + 4, group, 6);
    memcpy(broadcast + 10, ap, 6);
    memcpy(broadcast + 16, ap, 6);
    len = sizeof(broadcast);
    assert(!bip_verify(keys, broadcast, &len));
    assert(!bip_install(keys, 3, tk.material, 16, seq, 6));
    assert(!bip_install(keys, 4, tk.material, 16, seq, 5));
    assert(bip_install(keys, 4, tk.material, 16, seq, 6));
    broadcast[24] ^= 1;
    assert(!bip_verify(keys, broadcast, &len) && keys[0].ipn == 2);
    broadcast[24] ^= 1;
    assert(bip_verify(keys, broadcast, &len) && len == 26);
    assert(bip_install(keys, 4, tk.material, 16, seq, 6) && keys[0].ipn == 3);
    for (len = 0; len <= sizeof(broadcast); len++) {
        assert(!bip_verify(keys, broadcast, &len));
    }
    puts("PASS  Unicast management CCMP, separate replay state, multicast BIP and IGTK reinstall");
}

static void ft_sae_selection(void)
{
    const uint8_t mdie[] = {54, 3, 0x12, 0x34, 0};
    uint8_t rsne[] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                      1, 0, 0, 15, 172, 9, 192, 0};
    personal_ies_t offer = {.rsn = rsne, .mdie = mdie};
    for (unsigned ft = 0; ft < 2; ++ft) {
        station_t sta;
        assert(sta_init(&sta, client, "lab", 6));
        sta.ft_enabled = ft;
        assert(sta_secure(&sta, PERSONAL_WPA3, NULL, send_to_ap));
        personal_t *p = sta.security;
        assert(personal_set_sae(p, CEDAR_SAE_BOTH, (const uint8_t *)"test phrase", 11, NULL));
        rsne[19] = 9;
        assert(!!personal_compatible(p, &offer) == ft);
        assert(!personal_compatible(p, &(personal_ies_t){.rsn = rsne}));
        rsne[20] = 0;
        assert(!personal_compatible(p, &offer));
        rsne[20] = 192;
        rsne[19] = 4;
        assert(!personal_compatible(p, &offer));
        for (rsne[19] = 8; rsne[19] <= 8 + ft; ++rsne[19]) {
            assert(personal_prepare(p, &offer, client, ap, (const uint8_t *)"lab", 3));
            assert(personal_uses_sae(p) && p->pmf && personal_sae_sequence(p) == 1);
            assert(personal_uses_ft(p) == (rsne[19] == 9));
            assert(p->assoc_ie[0] == WLAN_EID_RSN && p->assoc_ie[19] == rsne[19]);
            personal_reset(p);
        }
        sta_deinit(&sta);
    }
    puts("PASS  Optional FT-SAE selects a WPA3 mobility domain and retains ordinary SAE fallback");
}

static void enhanced_open(void)
{
    station_t sta;
    assert(sta_init(&sta, client, "lab", 6));
    assert(sta_secure(&sta, PERSONAL_OWE, NULL, send_to_ap));
    personal_t *p = sta.security;
    assert(!personal_set_pmf(p, CEDAR_PMF_OPTIONAL));
    const uint8_t rsne[] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                            1, 0, 0, 15, 172, 18, 192, 0};
    const uint8_t psk[] = {48, 20, 1, 0, 0, 15, 172, 4, 1, 0, 0, 15, 172, 4,
                           1, 0, 0, 15, 172, 2, 192, 0};
    const personal_ies_t offer = {.rsn = rsne};
    assert(!personal_compatible(p, &(personal_ies_t){0}));
    assert(!personal_compatible(p, &(personal_ies_t){.rsn = psk}));
    assert(personal_compatible(p, &offer));
    uint8_t request[384], retry[384];
    for (unsigned join = 0; join < 2; ++join) {
        assert(personal_prepare(p, &offer, client, ap, (const uint8_t *)"lab", 3));
        assert(p->pmf && !personal_uses_sae(p) && !personal_uses_ft(p));
        size_t n = personal_assoc_ie(p, request, sizeof(request));
        assert(n > 2 && request[0] == WLAN_EID_RSN);
        size_t dh = 2 + request[1];
        assert(n == dh + 37 && request[dh] == WLAN_EID_EXTENSION && request[dh + 1] == 35);
        assert(request[dh + 2] == WLAN_EID_EXT_OWE_DH_PARAM && WPA_GET_LE16(request + dh + 3) == 19);
        assert(personal_assoc_ie(p, retry, sizeof(retry)) == n && !memcmp(request, retry, n));
        assert(!personal_associated(p, rsne, sizeof(rsne)));
        personal_reset(p);
    }
    sta_deinit(&sta);
    puts("PASS  OWE-only selection, group 19 association and retry, required peer parameters");
}

int main(void)
{
    ft_sae_selection();
    enhanced_open();
    management_integrity();
    saved_profiles();
    protected_vectors();
    qos_ccmp();
    handshake(PERSONAL_WPA2, WPA_CIPHER_CCMP, WPA_CIPHER_CCMP, STA_SCAN_PASSIVE);
    handshake(PERSONAL_WPA2, WPA_CIPHER_CCMP, WPA_CIPHER_TKIP, STA_SCAN_PASSIVE);
    handshake(PERSONAL_WPA2, WPA_CIPHER_TKIP, WPA_CIPHER_TKIP, STA_SCAN_PASSIVE);
    handshake(PERSONAL_WPA, WPA_CIPHER_CCMP, WPA_CIPHER_CCMP, STA_SCAN_PASSIVE);
    handshake(PERSONAL_WPA, WPA_CIPHER_TKIP, WPA_CIPHER_TKIP, STA_SCAN_PASSIVE);
    handshake(PERSONAL_WPA2, WPA_CIPHER_CCMP, WPA_CIPHER_CCMP, STA_SCAN_ACTIVE);
    handshake(PERSONAL_WPA2, WPA_CIPHER_CCMP, WPA_CIPHER_CCMP, STA_SCAN_DIRECTED);
#ifdef CONFIG_CEDARMAC_WDS
    assert(wired_count == 2);
    puts("PASS  WDS keeps WPA2 control local and exchanges full MTUs before and after rekey");
    wds_ccmp();
#endif
    handshake(PERSONAL_WPA, WPA_CIPHER_TKIP, WPA_CIPHER_TKIP, STA_SCAN_ACTIVE);
}
