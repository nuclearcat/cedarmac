// SPDX-License-Identifier: MIT
#include "now_frame.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t local[] = {2, 0, 0, 0, 0, 1};
static const uint8_t other[] = {2, 0, 0, 0, 0, 2};
static uint8_t frame[NOW_FRAME + 1], data[ESP_NOW_MAX_DATA_LEN_V2];
static now_message_t msg;

static void limits(void)
{
    assert(NOW_FRAME == 1544);
    for (unsigned i = 0; i < sizeof(data); ++i) {
        data[i] = i ^ (i >> 8);
    }
    uint8_t *f = frame + 1;
    for (size_t n = 1; n <= sizeof(data); ++n) {
        size_t wire = 32 + 7 * ((n + 249) / 250) + n;
        assert(!now_encode(f, wire - 1, local, other, now_oui, 0, data, n));
        assert(now_encode(f, wire, local, other, now_oui, 0xfedcba98, data, n) == wire);
        assert(now_header(f, wire));
        assert(!memcmp(f + 4, other, 6) && !memcmp(f + 10, local, 6));
        assert(now_decode(f + 24, wire - 24, now_oui, &msg));
        assert(msg.random == 0xfedcba98 && msg.len == n && msg.version == 2);
        assert(!memcmp(data, msg.data, n));
#ifndef CONFIG_CEDARMAC_NOW_ONLY
        memcpy(msg.data, f + NOW_HEADER, wire - NOW_HEADER);
        assert(now_decode(msg.data, wire - NOW_HEADER, now_oui, &msg));
        assert(msg.random == 0xfedcba98 && msg.len == n && msg.version == 2);
        assert(!memcmp(data, msg.data, n));
#endif
        assert(f[38] == (n > 250 ? 0x12 : 2));
    }
    for (size_t n = 0; n < NOW_FRAME - 24; ++n) {
        assert(!now_decode(f + 24, n, now_oui, &msg));
    }
    assert(!now_decode(f + 24, SIZE_MAX, now_oui, &msg));
    assert(!now_encode(f, NOW_FRAME, local, other, now_oui, 0, data, 0));
    assert(!now_encode(f, NOW_FRAME, local, other, now_oui, 0, data, SIZE_MAX));
    puts("PASS  ESP-NOW v2 all lengths through 1470 bytes, six elements and every truncation");
}

static void format(void)
{
    // One v1 element from the published ESP-NOW action frame layout.
    static const uint8_t sample[] = {
        127, 0x18, 0xfe, 0x34, 1, 2, 3, 4,
        221, 8, 0x18, 0xfe, 0x34, 4, 1, 5, 6, 7,
    };
    assert(now_decode(sample, sizeof(sample), now_oui, &msg));
    assert(msg.version == 1 && msg.len == 3 && !memcmp(msg.data, sample + 15, 3));
    uint8_t vendor[] = {2, 0, 1};
    size_t n = now_encode(frame, NOW_FRAME, local, now_broadcast, vendor, 0, data, 251);
    assert(n && !memcmp(frame + 4, now_broadcast, 6));
    assert(!now_decode(frame + 24, n - 24, now_oui, &msg));
    assert(now_decode(frame + 24, n - 24, vendor, &msg));
    for (unsigned k = 0; k < 2; ++k) {
        size_t base = 32 + k * 257;
        for (unsigned i = 0; i < 7; ++i) {
            frame[base + i] ^= 1;
            assert(!now_decode(frame + 24, n - 24, vendor, &msg));
            frame[base + i] ^= 1;
        }
    }
    for (unsigned i = 0; i <= 255; ++i) {
        frame[38] = i;
        assert(now_decode(frame + 24, n - 24, vendor, &msg) == (i == 0x12));
    }
    assert(!now_header(NULL, n));
    assert(!now_header(frame, 23));
    assert(now_header(frame, n));
    for (unsigned i = 0; i <= 255; ++i) {
        frame[1] = i;
        assert(now_header(frame, n) == !(i & 0x87));
    }
    frame[1] = 0;
    for (unsigned i = 0; i < 24; ++i) {
        if (i != 0 && i != 10 && (i < 16 || i > 22)) {
            continue;
        }
        frame[i] ^= 1;
        assert(!now_header(frame, n));
        frame[i] ^= 1;
    }
    puts("PASS  ESP-NOW v1 body, custom vendor element, header flags and continuation validation");
}

int main(void)
{
    limits();
    format();
}
