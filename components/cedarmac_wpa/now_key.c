// SPDX-License-Identifier: MIT
// Wrap local peer keys in RAM using hostap's RFC 3394 implementation.
// ESP-NOW separately uses the shared PMK to encrypt the LMK for the MAC.
#include "includes.h"
#include "common.h"
#include "crypto/aes_wrap.h"
#include "now_key.h"

bool now_key_wrap(const uint8_t kek[16], const uint8_t lmk[16], now_key_t *out)
{
    return aes_wrap(kek, 16, 2, lmk, out->bytes) == 0;
}

bool now_key_unwrap(const uint8_t kek[16], const now_key_t *in, uint8_t lmk[16])
{
    if (aes_unwrap(kek, 16, 2, in->bytes, lmk) != 0) {
        forced_memzero(lmk, 16);
        return false;
    }
    return true;
}

bool now_key_radio(const uint8_t pmk[16], const uint8_t lmk[16], uint8_t temporal[16])
{
    return aes_128_encrypt_block(pmk, lmk, temporal) == 0;
}
