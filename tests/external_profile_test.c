// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "external_profile.h"

static bool valid(const uint8_t *p, size_t size)
{
    char line[PROFILE_LINE + 1];
    assert(2 * size < sizeof(line));
    for (size_t i = 0; i < size; ++i) {
        snprintf(line + 2 * i, 3, "%02x", p[i]);
    }
    size_t key;
    if (!decode_profile(line, &key)) {
        return false;
    }
    assert(!memcmp(p, line, size));
    assert(key + p[2] + PROFILE_HEADER == size);
    return true;
}

int main(void)
{
    uint8_t p[PROFILE_HEADER + 32 + 65] = {1, 10, 1, 2, 0, 0, 0, 0, 1};
    uint8_t *name = p + PROFILE_HEADER;
    memset(name, 'a', 32 + 65);
    assert(valid(p, PROFILE_HEADER + 1 + 8));
    assert(!valid(p, PROFILE_HEADER + 1 + 7));
    p[2] = 32;
    assert(valid(p, sizeof(p) - 1));
    assert(!valid(p, sizeof(p)));
    name[32] = 'z';
    assert(!valid(p, sizeof(p) - 1));
    assert(valid(p, sizeof(p) - 2));
    name[32] = '\r';
    assert(!valid(p, sizeof(p) - 2));
    name[32] = 'A';
    name[31] = 0;
    assert(!valid(p, sizeof(p) - 1));
    name[31] = 0xff;
    p[0] = 11;
    for (p[1] = 1; p[1] <= 10; ++p[1]) {
        assert(valid(p, sizeof(p) - 1));
    }
    assert(!valid(p, sizeof(p) - 1));
    p[1] = 8;
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t saved = p[i];
        p[i] = i == 3 ? 1 : 0;
        assert(!valid(p, sizeof(p) - 1));
        p[i] = saved;
    }
    memset(p + 3, 0, 6);
    assert(!valid(p, sizeof(p) - 1));
    char line[] = "010a01020000000001616161616161616161";
    size_t key;
    line[12] = 'g';
    assert(!decode_profile(line, &key));
    line[12] = '0';
    line[sizeof(line) - 2] = 0;
    assert(!decode_profile(line, &key));
    puts("PASS  Private HT20 profile checks framing, SSID, BSSID, key, channel and listen interval");
}
