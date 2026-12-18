// SPDX-License-Identifier: MIT
// Shared station and SoftAP CCMP-128 framing with hostap's AES-CCM.
#include "frame_cipher.h"
#include "crypto/aes_wrap.h"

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
    aad[22] = hdr == 26 ? frame[24] & 15 : 0;
    aad[23] = 0;
    nonce[0] = aad[22];
    memcpy(nonce + 1, frame + 10, 6);
    for (unsigned i = 0; i < 6; ++i) {
        nonce[12 - i] = pn >> (8 * i);
    }
    return hdr - 2;
}

size_t ccmp_encrypt(struct cipher_buffer *work, struct temporal_key *key, unsigned key_id,
                    uint8_t *f, size_t hdr, size_t len, size_t capacity)
{
    if (key->alg != WPA_ALG_CCMP || key_id > 3 || key->tx_pn >= UINT64_C(0xffffffffffff) ||
        (hdr != 24 && hdr != 26) || len < hdr + 8 || len > hdr + MAX_LLC ||
        len + 16 > capacity || (f[1] & 0x40)) {
        return 0;
    }
    uint64_t pn = ++key->tx_pn;
    f[1] |= 0x40;
    size_t payload = len - hdr;
    uint8_t *iv = f + hdr, *out = iv + 8;
    memcpy(work->plain, iv, payload);
    WPA_PUT_LE16(iv, (uint16_t)pn);
    iv[2] = 0;
    iv[3] = 0x20 | (key_id << 6);
    WPA_PUT_LE32(iv + 4, (uint32_t)(pn >> 16));
#ifdef ESP_PLATFORM
    // The selected hardware key slot supplies encryption and the MIC.
    memcpy(out, work->plain, payload);
    memset(out + payload, 0, 8);
#else
    uint8_t aad[24], nonce[13];
    size_t aad_len = aad_nonce(f, hdr, pn, aad, nonce);
    if (aes_ccm_ae(key->material, 16, nonce, 8, work->plain, payload, aad, aad_len,
                   work->crypt, out + payload)) {
        return 0;
    }
    memcpy(out, work->crypt, payload);
#endif
    return len + 16;
}

const uint8_t *ccmp_decrypt(struct cipher_buffer *work, struct temporal_key *key,
                            const uint8_t *f, size_t hdr, size_t *length,
                            size_t stripped, bool commit)
{
    if (key->alg != WPA_ALG_CCMP || (hdr != 24 && hdr != 26) ||
        (stripped && stripped != 8) || *length < hdr + 24 - stripped || !(f[1] & 0x40)) {
        return NULL;
    }
    const uint8_t *iv = f + hdr, *data = iv + 8;
    if (iv[2] || (iv[3] & 0x3f) != 0x20 || (!(f[4] & 1) && (iv[3] >> 6))) {
        return NULL;
    }
    size_t payload = *length - hdr - 16 + stripped;
    uint64_t pn = ((uint64_t)WPA_GET_LE32(iv + 4) << 16) | WPA_GET_LE16(iv);
    unsigned stream = hdr == 26 ? f[24] & 15 : 16;
    bool amsdu = hdr == 26 && (f[24] & 0x80);
    if ((amsdu && (f[4] & 1)) || payload > (amsdu ? CEDARMAC_MAX_AMSDU : MAX_LLC) ||
        pn <= key->rx_pn[stream]) {
        return NULL;
    }
    // Only a successful hardware integrity check may supply stripped data.
    if (!stripped) {
        uint8_t aad[24], nonce[13];
        size_t aad_len = aad_nonce(f, hdr, pn, aad, nonce);
        memcpy(work->crypt, data, payload);
        if (aes_ccm_ad(key->material, 16, nonce, 8, work->crypt, payload, aad, aad_len,
                       data + payload, work->plain)) {
            return NULL;
        }
        data = work->plain;
    }
    if (commit) {
        key->rx_pn[stream] = pn;
    }
    *length = payload;
    return data;
}
