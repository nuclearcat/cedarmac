// SPDX-License-Identifier: MIT
// ESPTouch v2 uses AES-128-CBC with PKCS#7 padding and a sender-provided IV.
#include "includes.h"
#include "common.h"
#include "crypto/aes_wrap.h"
#include "esptouch_key.h"

bool esptouch_decrypt(const uint8_t key[16], const uint8_t iv[16],
                      uint8_t *data, size_t size, size_t plain)
{
    if (!size || size % 16 || size <= plain || size - plain > 16 ||
        aes_128_cbc_decrypt(key, iv, data, size)) {
        forced_memzero(data, size);
        return false;
    }
    uint8_t diff = 0;
    for (size_t i = plain; i < size; ++i) {
        diff |= data[i] ^ (size - plain);
    }
    if (diff) {
        forced_memzero(data, size);
        return false;
    }
    return true;
}
