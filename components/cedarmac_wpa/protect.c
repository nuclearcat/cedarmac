// SPDX-License-Identifier: MIT
// Data protection for three-address frames. The ESP32 MAC handles transmit
// encryption and can verify the CCMP MIC or TKIP ICV on receive.
// The RSN supplicant supplies separate transmit/receive Michael keys for TKIP.
#include "private.h"
#include "crypto/aes_i.h"
#include "crypto/aes_wrap.h"
#include "crypto/crypto.h"
#include "utils/crc32.h"

#define PN_MAX UINT64_C(0xffffffffffff)

static uint8_t priority(const uint8_t *frame, size_t hdr)
{
    return hdr == 26 ? frame[24] & 15 : 0;
}

// CCMP-128, IEEE 802.11. Duration, sequence number and mutable header bits
// are excluded from authentication. The hardware assigns the sequence at TX.
static size_t aad_nonce(const uint8_t *frame, size_t hdr, uint64_t pn,
                        uint8_t aad[24], uint8_t nonce[13])
{
    aad[0] = frame[0] & 0x8f;
    aad[1] = frame[1] & 0xc7;
    memcpy(aad + 2, frame + 4, 18);
    aad[20] = frame[22] & 15;
    aad[21] = 0;
    aad[22] = priority(frame, hdr);
    aad[23] = 0;
    nonce[0] = aad[22];
    memcpy(nonce + 1, frame + 10, 6);
    for (unsigned i = 0; i < 6; ++i) {
        nonce[12 - i] = pn >> (8 * i);
    }
    return hdr - 2;
}

// TKIP phase 1 and 2 key mixing. The two 16-bit S-boxes are made from
// the same AES table already linked for the supplicant's key unwrap.
static uint16_t tkip_s(uint16_t x)
{
    uint32_t a = Te0[x & 255], b = Te0[x >> 8];
    return ((a >> 16) & 0xff00) ^ (a & 0xff) ^ ((b & 0xff) << 8) ^ (b >> 24);
}

static uint16_t ror1(uint16_t x)
{
    return (x >> 1) | (x << 15);
}

static void tkip_crypt(const uint8_t *tk, const uint8_t *ta, const uint8_t *iv,
                       uint8_t *data, size_t len)
{
    uint16_t w[6] = {WPA_GET_LE16(iv + 4), WPA_GET_LE16(iv + 6), WPA_GET_LE16(ta),
                     WPA_GET_LE16(ta + 2), WPA_GET_LE16(ta + 4), 0};
    for (unsigned i = 0; i < 8; ++i) {
        unsigned j = (i & 1) * 2;
        for (unsigned k = 0; k < 5; ++k) {
            w[k] += tkip_s(w[(k + 4) % 5] ^ WPA_GET_LE16(tk + j + 4 * (k % 4)));
        }
        w[4] += i;
    }
    w[5] = w[4] + ((uint16_t)iv[0] << 8) + iv[2];
    for (unsigned i = 0; i < 6; ++i) {
        w[i] += tkip_s(w[(i + 5) % 6] ^ WPA_GET_LE16(tk + 2 * i));
    }
    w[0] += ror1(w[5] ^ WPA_GET_LE16(tk + 12));
    w[1] += ror1(w[0] ^ WPA_GET_LE16(tk + 14));
    for (unsigned i = 2; i < 6; ++i) {
        w[i] += ror1(w[i - 1]);
    }
    uint8_t seed[16] = {iv[0], iv[1], iv[2], (w[5] ^ WPA_GET_LE16(tk)) >> 1};
    for (unsigned i = 0; i < 6; ++i) {
        WPA_PUT_LE16(seed + 4 + 2 * i, w[i]);
    }
    rc4_skip(seed, sizeof(seed), 0, data, len);
    forced_memzero(seed, sizeof(seed));
    forced_memzero(w, sizeof(w));
}

static void michael_block(uint32_t *left, uint32_t *right, uint32_t word)
{
    uint32_t l = *left ^ word, r = *right;
    r ^= (l << 17) | (l >> 15);
    l += r;
    r ^= ((l & 0x00ff00ff) << 8) | ((l & 0xff00ff00) >> 8);
    l += r;
    r ^= (l << 3) | (l >> 29);
    l += r;
    r ^= (l >> 2) | (l << 30);
    *left = l + r;
    *right = r;
}

static void michael(const uint8_t *key, const uint8_t *da, const uint8_t *sa, uint8_t tid,
                    const uint8_t *data, size_t len, uint8_t mic[8])
{
    uint32_t l = WPA_GET_LE32(key), r = WPA_GET_LE32(key + 4);
    uint8_t addresses[12];
    memcpy(addresses, da, 6);
    memcpy(addresses + 6, sa, 6);
    for (size_t i = 0; i < sizeof(addresses); i += 4) {
        michael_block(&l, &r, WPA_GET_LE32(addresses + i));
    }
    michael_block(&l, &r, tid);
    while (len >= 4) {
        michael_block(&l, &r, WPA_GET_LE32(data));
        data += 4;
        len -= 4;
    }
    uint8_t end[4] = {0};
    memcpy(end, data, len);
    end[len] = 0x5a;
    michael_block(&l, &r, WPA_GET_LE32(end));
    michael_block(&l, &r, 0);
    WPA_PUT_LE32(mic, l);
    WPA_PUT_LE32(mic + 4, r);
}

size_t personal_encrypt(personal_t *p, uint8_t *f, size_t len, size_t capacity)
{
    struct temporal_key *key = &p->ptk;
    bool tkip = key->alg == WPA_ALG_TKIP;
    size_t extra = tkip ? 20 : 16;
    // Only ordinary data and three-address QoS data with a single MSDU.
    size_t hdr = len && f[0] == 0x88 ? 26 : 24;
    if (len < hdr + 8 || len > hdr + MAX_LLC || capacity < len + extra ||
        (hdr == 26 ? tkip || (f[24] & 0x80) : f[0] != 0x08) ||
        (f[1] != 1 && f[1] != 2) || (!tkip && key->alg != WPA_ALG_CCMP) ||
        key->tx_pn >= PN_MAX || p->failed) {
        return 0;
    }
#ifdef ESP_PLATFORM
    if (f[1] != 1 || !wmac_has_pairwise_key(ESP32_WMAC)) {
        return 0;
    }
#endif
    uint64_t pn = ++key->tx_pn;
    f[1] |= 0x40;
    size_t payload = len - hdr;
    uint8_t *iv = f + hdr, *out = iv + 8;
    memcpy(p->plain, iv, payload);
    iv[3] = 0x20; // ExtIV, pairwise key ID 0
    WPA_PUT_LE32(iv + 4, (uint32_t)(pn >> 16));
    if (tkip) {
        iv[0] = pn >> 8;
        iv[1] = (iv[0] | 0x20) & 0x7f;
        iv[2] = pn;
        memcpy(out, p->plain, payload);
        bool to_ds = f[1] & 1;
        michael(key->material + 16, f + (to_ds ? 16 : 4), f + (to_ds ? 10 : 16),
                0, out, payload, out + payload);
#ifdef ESP_PLATFORM
        // Hardware performs TKIP mixing, encryption and ICV. Michael is per MSDU.
        memset(out + payload + 8, 0, 4);
#else
        uint32_t icv = ieee80211_crc32(out, payload + 8);
        WPA_PUT_LE32(out + payload + 8, icv);
        tkip_crypt(key->material, f + 10, iv, out, payload + 12);
#endif
    } else {
        WPA_PUT_LE16(iv, (uint16_t)pn);
        iv[2] = 0;
#ifdef ESP_PLATFORM
        // Slot 4 encrypts and appends the eight-byte CCMP MIC during TX.
        memcpy(out, p->plain, payload);
        memset(out + payload, 0, 8);
#else
        uint8_t aad[24], nonce[13];
        size_t aad_len = aad_nonce(f, hdr, pn, aad, nonce);
        if (aes_ccm_ae(key->material, 16, nonce, 8, p->plain, payload, aad, aad_len,
                       p->crypt, out + payload)) {
            return 0;
        }
        memcpy(out, p->crypt, payload);
#endif
    }
    return len + extra;
}

static void mic_failure(personal_t *p, bool pairwise, int64_t now)
{
    // Report only a valid-ICV TKIP frame with an invalid Michael MIC.
    wpa_sm_key_request(p->sm, 1, pairwise);
    if (p->last_mic_failure && now - p->last_mic_failure < 60000) {
        p->blocked_until = now + 60000;
        p->failed = true;
        p->last_mic_failure = 0;
    } else {
        p->last_mic_failure = now;
    }
}

static const uint8_t *decrypt(personal_t *p, const uint8_t *f, size_t hdr,
                              size_t *length, int64_t now, size_t stripped, bool commit)
{
    if (p->failed || (hdr != 24 && hdr != 26) || *length < hdr + 8 || !(f[1] & 0x40)) {
        return NULL;
    }
    const uint8_t *iv = f + hdr, *data = iv + 8;
    unsigned idx = iv[3] >> 6;
    bool group = f[4] & 1;
    if ((iv[3] & 0x3f) != 0x20 || (!group && idx != 0)) {
        return NULL;
    }
    struct temporal_key *key = group ? &p->gtk[idx] : &p->ptk;
    bool tkip = key->alg == WPA_ALG_TKIP;
    size_t extra = tkip ? 20 : 16;
    if (stripped && stripped != (tkip ? 4 : 8)) {
        return NULL;
    }
    extra -= stripped;
    if ((!tkip && (key->alg != WPA_ALG_CCMP || iv[2])) ||
        (tkip && iv[1] != ((iv[0] | 0x20) & 0x7f)) || *length < hdr + extra + 8) {
        return NULL;
    }
    size_t payload = *length - hdr - extra;
    uint64_t pn = (uint64_t)WPA_GET_LE32(iv + 4) << 16;
    pn |= tkip ? ((uint16_t)iv[0] << 8) | iv[2] : WPA_GET_LE16(iv);
    unsigned stream = hdr == 26 ? priority(f, hdr) : 16;
    bool amsdu = hdr == 26 && (f[24] & 0x80);
    if ((amsdu && (tkip || group)) || payload > (amsdu ? CEDARMAC_MAX_AMSDU : MAX_LLC) ||
        pn <= key->rx_pn[stream]) {
        return NULL;
    }
    if (stripped && !tkip) {
        if (commit) {
            key->rx_pn[stream] = pn;
        }
        *length = payload;
        return data;
    }
    if (tkip) {
        memcpy(p->plain, data, payload + 12 - stripped);
        if (!stripped) {
            tkip_crypt(key->material, f + 10, iv, p->plain, payload + 12);
            if (ieee80211_crc32(p->plain, payload + 8) != WPA_GET_LE32(p->plain + payload + 8)) {
                return NULL;
            }
        }
        uint8_t mic[8];
        bool to_ds = f[1] & 1;
        michael(key->material + 24, f + (to_ds ? 16 : 4), f + (to_ds ? 10 : 16),
                priority(f, hdr), p->plain, payload, mic);
        if (os_memcmp_const(mic, p->plain + payload, sizeof(mic))) {
            mic_failure(p, !group, now);
            return NULL;
        }
    } else {
        uint8_t aad[24], nonce[13];
        size_t aad_len = aad_nonce(f, hdr, pn, aad, nonce);
        memcpy(p->crypt, data, payload);
        if (aes_ccm_ad(key->material, 16, nonce, 8, p->crypt, payload, aad, aad_len,
                       data + payload, p->plain)) {
            return NULL;
        }
    }
    if (commit) {
        key->rx_pn[stream] = pn;
    }
    *length = payload;
    return p->plain;
}

const uint8_t *personal_decrypt(personal_t *p, const uint8_t *f, size_t hdr,
                                size_t *length, int64_t now, size_t stripped)
{
    return decrypt(p, f, hdr, length, now, stripped, true);
}

bool personal_check_qos(personal_t *p, const uint8_t *f, size_t length, size_t stripped)
{
    return length >= 26 && f[0] == 0x88 && !(f[4] & 1) && p->ptk.alg == WPA_ALG_CCMP &&
           decrypt(p, f, 26, &length, 0, stripped, false);
}
