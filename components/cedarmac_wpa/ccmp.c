// SPDX-License-Identifier: MIT
// Shared station and SoftAP CCMP-128 framing with hostap's AES-CCM.
#include "frame_cipher.h"
#include "now_key.h"
#include "data_header.h"
#include "crypto/aes_wrap.h"
#include "common/ieee802_11_defs.h"

static bool robust_header(const uint8_t *f)
{
    return (f[0] == 0xa0 || f[0] == 0xc0 || f[0] == 0xd0) &&
           !(f[1] & 0x87) && !(f[22] & 15);
}

#ifdef CONFIG_CEDARMAC_WDS
enum { MAX_AAD = 30 };
#else
enum { MAX_AAD = 24 };
#endif

// CCMP-128, IEEE 802.11. Duration, sequence number and mutable header bits
// are excluded from authentication. The hardware assigns the sequence at TX.
static size_t aad_nonce(const uint8_t *frame, size_t hdr, uint64_t pn,
                        uint8_t aad[MAX_AAD], uint8_t nonce[13])
{
    bool mgmt = (frame[0] & 0x0c) == 0;
    aad[0] = mgmt ? frame[0] : frame[0] & 0x8f;
    aad[1] = frame[1] & 0xc7;
    memcpy(aad + 2, frame + 4, 18);
    aad[20] = frame[22] & 15;
    aad[21] = 0;
    size_t n = 22;
#ifdef CONFIG_CEDARMAC_WDS
    if (hdr > 26) {
        memcpy(aad + n, frame + 24, 6);
        n += 6;
    }
#endif
    nonce[0] = mgmt ? 0x10 : 0;
    if (frame[0] == 0x88) {
        nonce[0] = frame[hdr - 2] & 15;
        aad[n++] = nonce[0];
        aad[n++] = 0;
    }
    memcpy(nonce + 1, frame + 10, 6);
    for (unsigned i = 0; i < 6; ++i) {
        nonce[12 - i] = pn >> (8 * i);
    }
    return n;
}

// A PMF-enabled interface delivers all management frames intact. ESP-NOW
// has a separate key ID and replay counter from ordinary robust actions.
bool now_key_open(const uint8_t temporal[16], const uint8_t *f, size_t len,
                  uint64_t pn, uint8_t *plain, size_t capacity)
{
    // hostap uses word loads and writes a whole final AES block.
    if ((uintptr_t)f % 4 || (uintptr_t)plain % 4 || len <= 24 + 16 ||
        len - 40 > capacity - capacity % 16 || f[0] != 0xd0 || !(f[1] & 0x40) ||
        (f[4] & 1) || !robust_header(f) || f[26] || f[27] != 0xe0) {
        return false;
    }
    uint8_t aad[MAX_AAD], nonce[13];
    size_t aad_len = aad_nonce(f, 24, pn, aad, nonce);
    // ESP32 sends vendor actions through the non-QoS data CCMP engine.
    // Use its subtype mask and priority octet, independently of PMF.
    aad[0] &= 0x8f;
    nonce[0] = 0;
    return aes_ccm_ad(temporal, 16, nonce, 8, f + 32, len - 40, aad, aad_len,
                      f + len - 8, plain) == 0;
}

size_t ccmp_encrypt(struct cipher_buffer *work, struct temporal_key *key, unsigned key_id,
                    uint8_t *f, size_t hdr, size_t len, size_t capacity)
{
    if (key->alg != WPA_ALG_CCMP || key_id > 3 || key->tx_pn >= UINT64_C(0xffffffffffff) ||
        len < 24 || hdr != data_header_size(f) || len > hdr + MAX_LLC ||
        len + 16 > capacity || (f[1] & 0x40) ||
        ((f[0] & 0x0c) == 0 ? hdr != 24 || len < hdr + 2 || key_id || (f[4] & 1) || !robust_header(f)
                            : len < hdr + data_min_body(f))) {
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
    if ((f[0] & 0x0c) == 8) {
        // The selected hardware key slot supplies data encryption and the MIC.
        memcpy(out, work->plain, payload);
        memset(out + payload, 0, 8);
        return len + 16;
    }
#endif
    uint8_t aad[MAX_AAD], nonce[13];
    size_t aad_len = aad_nonce(f, hdr, pn, aad, nonce);
    if (aes_ccm_ae(key->material, 16, nonce, 8, work->plain, payload, aad, aad_len,
                   work->crypt, out + payload)) {
        return 0;
    }
    memcpy(out, work->crypt, payload);
    return len + 16;
}

const uint8_t *ccmp_decrypt(struct cipher_buffer *work, struct temporal_key *key,
                            const uint8_t *f, size_t hdr, size_t *length,
                            size_t stripped, bool commit)
{
    if (key->alg != WPA_ALG_CCMP || *length < 24 || hdr != data_header_size(f) ||
        (stripped && stripped != 8) || *length < hdr + 17 - stripped || !(f[1] & 0x40)) {
        return NULL;
    }
    bool mgmt = (f[0] & 0x0c) == 0;
    if (mgmt ? hdr != 24 || (f[4] & 1) || !robust_header(f) || *length < hdr + 18 - stripped
             : *length < hdr + 16 + data_min_body(f) - stripped) {
        return NULL;
    }
    const uint8_t *iv = f + hdr, *data = iv + 8;
    if (iv[2] || (iv[3] & 0x3f) != 0x20 || (!(f[4] & 1) && (iv[3] >> 6))) {
        return NULL;
    }
    size_t payload = *length - hdr - 16 + stripped;
    uint64_t pn = ((uint64_t)WPA_GET_LE32(iv + 4) << 16) | WPA_GET_LE16(iv);
    bool qos = f[0] == 0x88;
    unsigned stream = mgmt ? 17 : qos ? f[hdr - 2] & 15 : 16;
    bool amsdu = qos && (f[hdr - 2] & 0x80);
    if ((amsdu && (f[4] & 1)) || payload > (amsdu ? CEDARMAC_MAX_AMSDU : MAX_LLC) ||
        pn <= key->rx_pn[stream]) {
        return NULL;
    }
    // Only a successful hardware integrity check may supply stripped data.
    if (!stripped) {
        uint8_t aad[MAX_AAD], nonce[13];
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

const uint8_t *ccmp_open_mgmt(struct cipher_buffer *work, struct temporal_key *key,
                              const uint8_t *f, size_t *length, size_t stripped)
{
    size_t len = *length;
    if (stripped || len < 24 || !robust_header(f)) {
        return NULL;
    }
    const uint8_t *body = ccmp_decrypt(work, key, f, 24, &len, stripped, true);
    if (!body) {
        return NULL;
    }
    memcpy(work->crypt, f, 24);
    memcpy(work->crypt + 24, body, len);
    *length = 24 + len;
    return work->crypt;
}

static uint64_t read_ipn(const uint8_t seq[6])
{
    return WPA_GET_LE32(seq) | ((uint64_t)WPA_GET_LE16(seq + 4) << 32);
}

bool bip_install(struct integrity_key keys[2], int id, const uint8_t *key, size_t len,
                 const uint8_t *seq, size_t slen)
{
    if ((id != 4 && id != 5) || !key || len != 16 || !seq || slen != 6) {
        return false;
    }
    struct integrity_key *slot = &keys[id - 4];
    uint64_t ipn = read_ipn(seq);
    if (!slot->valid || os_memcmp_const(slot->key, key, 16)) {
        memcpy(slot->key, key, 16);
        slot->valid = true;
        slot->ipn = ipn;
    } else if (ipn > slot->ipn) {
        slot->ipn = ipn;
    }
    return true;
}

bool bip_verify(struct integrity_key keys[2], const uint8_t *f, size_t *length)
{
    // BIP-CMAC-128 covers the masked FC and addresses, then the entire body
    // including the trailing MMIE, with its eight MIC bytes treated as zero.
    size_t len = *length;
    if (len < 24 + 2 + 18 || len > 24 + MAX_LLC || !(f[4] & 1) || (f[1] & 0x40) ||
        !robust_header(f)) {
        return false;
    }
    const uint8_t *mmie = f + len - 18;
    unsigned id = WPA_GET_LE16(mmie + 2);
    if (mmie[0] != WLAN_EID_MMIE || mmie[1] != 16 || (id != 4 && id != 5)) {
        return false;
    }
    struct integrity_key *slot = &keys[id - 4];
    uint64_t ipn = read_ipn(mmie + 4);
    if (!slot->valid || ipn <= slot->ipn) {
        return false;
    }
    uint8_t aad[20] = { f[0], f[1] & 0xc7 }, mic[16];
    memcpy(aad + 2, f + 4, 18);
    static const uint8_t zero[8] = {0};
    const uint8_t *parts[] = { aad, f + 24, zero };
    const size_t sizes[] = { sizeof(aad), len - 24 - 8, sizeof(zero) };
    if (omac1_aes_128_vector(slot->key, ARRAY_SIZE(parts), parts, sizes, mic) ||
        os_memcmp_const(mic, mmie + 10, 8)) {
        return false;
    }
    slot->ipn = ipn;
    *length -= 18;
    return true;
}
