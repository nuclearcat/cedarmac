// SPDX-License-Identifier: MIT
// Private HT20 fixture only. The caller wipes the decoded line after use.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { PROFILE_HEADER = 9, PROFILE_LINE = 2 + 2 * (PROFILE_HEADER + 32 + 64) };

// Decode in place. The header is channel, listen interval, SSID length
// and six BSSID bytes. The remaining bytes are the SSID and WPA2 key.
static bool decode_profile(char *line, size_t *key_len)
{
    static const char digits[] = "0123456789abcdef";
    size_t n = strlen(line);
    if (n < 2 * (PROFILE_HEADER + 1 + 8) || n > PROFILE_LINE - 2 || n % 2 ||
        strspn(line, digits) != n) {
        return false;
    }
    uint8_t *p = (uint8_t *)line;
    for (size_t i = 0; i < n / 2; ++i) {
        p[i] = 16 * (strchr(digits, line[2 * i]) - digits) +
               (strchr(digits, line[2 * i + 1]) - digits);
    }
    size_t name = p[2], size = n / 2 - PROFILE_HEADER;
    if ((p[0] != 1 && p[0] != 6 && p[0] != 11) || (p[1] != 8 && p[1] != 10) ||
        (p[3] & 1) || !memcmp(p + 3, (uint8_t[6]){0}, 6) || !name || name > 32 ||
        size < name + 8 || size > name + 64 || memchr(p + PROFILE_HEADER, 0, name)) {
        return false;
    }
    for (size_t i = name; i < size; ++i) {
        uint8_t c = p[PROFILE_HEADER + i];
        if (c < 32 || c > 126 || (size == name + 64 && !strchr("0123456789abcdefABCDEF", c))) {
            return false;
        }
    }
    *key_len = size - name;
    return true;
}
