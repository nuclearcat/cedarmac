// SPDX-License-Identifier: MIT
#include "includes.h"
#include "common.h"
#include "crypto/sha1.h"
#include "profile_key.h"

bool profile_key(const char *ssid, const uint8_t password[64], uint8_t key[32])
{
    size_t n = strnlen((const char *)password, 64);
    if (n == 64) {
        return hexstr2bin((const char *)password, key, 32) == 0;
    }
    return n >= 8 && pbkdf2_sha1((const char *)password, (const uint8_t *)ssid,
                                 strlen(ssid), 4096, key, 32) == 0;
}
