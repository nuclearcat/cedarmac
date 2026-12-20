// SPDX-License-Identifier: MIT
#include "esptouch.h"
#include "esptouch_vectors.h"
#ifdef CONFIG_CEDARMAC_AIRKISS
#include "airkiss_vectors.h"
#endif
#include <assert.h>
#include <stdio.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static const uint8_t uplink[24] = {
    0x88, 0x41, 0, 0, 2,0,0,0,0,1, 2,0,0,0,0,2, 1,0,0x5e,0,0,1,
};
static const uint8_t downlink[24] = {
    0x08, 0x02, 0, 0, 255,255,255,255,255,255, 2,0,0,0,0,1, 2,0,0,0,0,2,
};

static touch_result_t feed(esptouch_t *s, const uint8_t *h, const uint16_t *p, size_t n)
{
    touch_result_t result = TOUCH_IGNORE;
    for (size_t i = 0; i < n && result != TOUCH_COMPLETE; ++i) {
        result = esptouch_rx(s, h, p[i] + (h[0] == 0x88 ? 82 : 64));
    }
    return result;
}

static void v1(void)
{
    esptouch_t s = {0};
    assert(feed(&s, uplink, v1_test, 4) == TOUCH_LOCK);
    assert(feed(&s, downlink, v1_test, COUNT(v1_test)) == TOUCH_IGNORE);
    uint8_t other[24];
    memcpy(other, uplink, sizeof(other));
    other[15]++;
    assert(feed(&s, other, v1_test, COUNT(v1_test)) == TOUCH_IGNORE);
    // One lost triple. A corrupted repeat must fail the CRC, then recover.
    assert(feed(&s, uplink, v1_test + 7, COUNT(v1_test) - 7) != TOUCH_COMPLETE);
    uint16_t bad[] = {v1_test[4], v1_test[5], v1_test[6] + 1};
    assert(feed(&s, uplink, bad, 3) != TOUCH_COMPLETE);
    assert(feed(&s, uplink, v1_test + 4, 3) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "cedar.test"));
    assert(!strcmp((char *)s.event.password, "only-a-test"));
    assert(s.event.type == SC_TYPE_ESPTOUCH && s.event.token == 30);
    assert(!memcmp(s.event.cellphone_ip, "\xc0\x00\x02\x11", 4));
    assert(s.event.bssid_set && !memcmp(s.event.bssid, uplink + 4, 6));

    s = (esptouch_t){0};
    assert(feed(&s, downlink, v1_open, COUNT(v1_open)) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "fixture") && !s.event.password[0]);
    assert(s.event.token == 16 && !memcmp(s.event.bssid, downlink + 10, 6));

    s = (esptouch_t){0};
    memcpy(other, uplink, sizeof(other));
    other[9]++;
    assert(feed(&s, other, v1_test, COUNT(v1_test)) != TOUCH_COMPLETE);
    assert(!s.event.ssid[0] && !s.event.password[0]);
    puts("PASS ESPTouch v1 Android vectors, loss, repeats, AP and sender binding");
}

static const uint8_t test_key[] = "example-test-key";
static const uint8_t different[] = "another-test-key";

static esptouch_t v2_setup(const uint8_t *key)
{
    return (esptouch_t){.type = SC_TYPE_ESPTOUCH_V2, .key = key};
}

static void v2(void)
{
    esptouch_t s = v2_setup(NULL);
    assert(feed(&s, downlink, v2_open, COUNT(v2_open)) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_ESPTOUCH_V2 && s.event.token == 1);
    assert(!strcmp((char *)s.event.ssid, "fixture") && !s.event.password[0]);
    s = v2_setup(NULL);
    assert(feed(&s, uplink, v2_text, COUNT(v2_text)) == TOUCH_COMPLETE);
    assert(s.event.token == 0 && !strcmp((char *)s.event.ssid, "cedar.test"));
    assert(!strcmp((char *)s.event.password, "only-a-test"));
    assert(!memcmp(s.v2.reserved, "sample", 7));
    s = v2_setup(NULL);
    assert(feed(&s, uplink, v2_utf8, COUNT(v2_utf8)) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "cèdre.test"));
    assert(!memcmp(s.v2.reserved, (uint8_t[]){0,255,1,2,3,4,5}, 7));
    puts("PASS ESPTouch v2 Android text, UTF-8 and binary reserved data");

    s = v2_setup(test_key);
    assert(feed(&s, uplink, v2_fixed, COUNT(v2_fixed)) != TOUCH_COMPLETE);
    assert(!s.event.password[0] && !s.event.ssid[0]);
    s = v2_setup(test_key);
    assert(feed(&s, downlink, v2_random, COUNT(v2_random)) == TOUCH_COMPLETE);
    assert(s.event.token == 3 && !strcmp((char *)s.event.password, "only-a-test"));
    assert(!memcmp(s.v2.reserved, "sample", 7));
    s = v2_setup(test_key);
    assert(feed(&s, uplink, v2_max, COUNT(v2_max)) == TOUCH_COMPLETE);
    for (unsigned i = 0; i < 64; ++i) {
        assert(!s.v2.reserved[i]);
        assert(s.event.password[i] == "0123456789abcdef"[i % 16]);
        assert(s.event.ssid[i % 32] == s.event.password[i]);
    }
    puts("PASS ESPTouch v2 AES-CBC, rejection of legacy fixed IV, full-size fields and padding");

    s = v2_setup(test_key);
    assert(feed(&s, uplink, v2_text, COUNT(v2_text)) != TOUCH_COMPLETE);
    assert(!s.event.password[0]);
    s = v2_setup(NULL);
    assert(feed(&s, downlink, v2_random, COUNT(v2_random)) != TOUCH_COMPLETE);
    s = v2_setup(different);
    assert(feed(&s, uplink, v2_random, COUNT(v2_random)) != TOUCH_COMPLETE);
    assert(!s.event.password[0] && !s.event.ssid[0]);
    uint16_t damaged[COUNT(v2_random)];
    memcpy(damaged, v2_random, sizeof(damaged));
    damaged[15] ^= 4;
    s = v2_setup(test_key);
    assert(feed(&s, uplink, damaged, COUNT(damaged)) != TOUCH_COMPLETE);
    // Only the header and the previously corrupt block need repeating.
    assert(feed(&s, uplink, v2_random, 23) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.password, "only-a-test"));
    puts("PASS ESPTouch v2 encryption policy, incorrect test key and damaged block recovery");
}

#ifdef CONFIG_CEDARMAC_AIRKISS
static void airkiss(void)
{
    uint8_t phone[24];
    memcpy(phone, uplink, sizeof(phone));
    memset(phone + 16, 0xff, 6);
    esptouch_t s = {.type = SC_TYPE_AIRKISS};
    assert(feed(&s, uplink, air_psk, COUNT(air_psk)) == TOUCH_IGNORE);
    assert(!s.direction); // AirKiss requires a broadcast.
    assert(feed(&s, phone, air_psk, 4) == TOUCH_HINT);
    // An 802.11 retry of the last guide does not break the sequence.
    phone[1] |= 8;
    assert(feed(&s, phone, air_psk + 3, 1) == TOUCH_IGNORE);
    phone[1] &= ~8;
    assert(feed(&s, phone, air_psk + 4, 4) == TOUCH_LOCK);
    assert(feed(&s, downlink, air_psk + 8, COUNT(air_psk) - 8) == TOUCH_IGNORE);
    phone[15]++;
    assert(feed(&s, phone, air_psk + 8, COUNT(air_psk) - 8) == TOUCH_IGNORE);
    phone[15]--;
    phone[9]++;
    assert(feed(&s, phone, air_psk + 8, COUNT(air_psk) - 8) == TOUCH_IGNORE);
    phone[9]--;
    // Drop block zero. A damaged repeat must not complete setup.
    feed(&s, phone, air_psk + 8, 12);
    assert(feed(&s, phone, air_psk + 26, COUNT(air_psk) - 26) != TOUCH_COMPLETE);
    uint16_t damaged[6];
    memcpy(damaged, air_psk + 20, sizeof(damaged));
    damaged[2] ^= 1;
    assert(feed(&s, phone, damaged, COUNT(damaged)) != TOUCH_COMPLETE);
    assert(!s.event.ssid[0] && !s.event.password[0]);
    assert(feed(&s, phone, air_psk + 16, 10) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_AIRKISS && s.event.token == 63);
    assert(s.event.bssid_set && !memcmp(s.event.bssid, phone + 4, 6));
    assert(!strcmp((char *)s.event.ssid, "fixture"));
    assert(!strcmp((char *)s.event.password, "only-a-test"));
    puts("PASS AirKiss Tencent sender, retries, loss, direction, AP and phone binding");

    s = (esptouch_t){.type = SC_TYPE_AIRKISS};
    assert(feed(&s, downlink, air_open, COUNT(air_open)) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "fixture") && !s.event.password[0] && s.event.token == 255);
    s = (esptouch_t){.type = SC_TYPE_AIRKISS};
    assert(feed(&s, downlink, air_short, COUNT(air_short)) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "x") && !s.event.password[0] && s.event.token == 37);
    s = (esptouch_t){.type = SC_TYPE_AIRKISS};
    assert(feed(&s, downlink, air_utf8, COUNT(air_utf8)) == TOUCH_COMPLETE);
    assert(!strcmp((char *)s.event.ssid, "cèdre.test") && s.event.token == 191);
    s = (esptouch_t){.type = SC_TYPE_AIRKISS};
    assert(feed(&s, downlink, air_max, COUNT(air_max)) == TOUCH_COMPLETE);
    assert(s.event.token == 0);
    for (unsigned i = 0; i < 64; ++i) {
        assert(s.event.password[i] == "0123456789abcdef"[i % 16]);
        assert(s.event.ssid[i % 32] == s.event.password[i]);
    }
    puts("PASS AirKiss open, UTF-8, short and full-size fields, zero and high tokens");

    // Invalid total, SSID checksum, prefix checksum or block index.
    for (unsigned i = 0; i < 4; ++i) {
        uint16_t bad[COUNT(air_open)];
        memcpy(bad, air_open, sizeof(bad));
        if (i == 0) {
            bad[12] = 6; // 104 bytes, beyond the largest layout.
        } else if (i == 1) {
            bad[15] ^= 1;
        } else if (i == 2) {
            bad[19] ^= 1;
        } else {
            bad[21] = 255;
        }
        s = (esptouch_t){.type = SC_TYPE_AIRKISS};
        assert(feed(&s, downlink, bad, COUNT(bad)) != TOUCH_COMPLETE);
        assert(!s.event.ssid[0] && !s.event.password[0]);
        assert(feed(&s, downlink, air_open + 8, COUNT(air_open) - 8) == TOUCH_COMPLETE);
    }
    puts("PASS AirKiss control checks, block bounds and recovery after invalid data");
}

static void combined(void)
{
    uint8_t other[24];
    memcpy(other, downlink, sizeof(other));
    other[21]++; // Second phone, same AP and direction.
    esptouch_t s = {.type = SC_TYPE_ESPTOUCH_AIRKISS};
    assert(feed(&s, other, air_psk, 4) == TOUCH_HINT);
    assert(feed(&s, downlink, v1_open, 3) == TOUCH_IGNORE);
    assert(!s.direction && s.type == SC_TYPE_ESPTOUCH_AIRKISS);
    assert(feed(&s, other, air_psk + 4, 4) == TOUCH_LOCK);
    assert(s.type == SC_TYPE_AIRKISS);
    assert(feed(&s, downlink, v1_open, COUNT(v1_open)) == TOUCH_IGNORE);
    assert(feed(&s, other, air_psk + 8, COUNT(air_psk) - 8) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_AIRKISS && s.event.token == 63);
    assert(!strcmp((char *)s.event.password, "only-a-test"));

    s = (esptouch_t){.type = SC_TYPE_ESPTOUCH_AIRKISS};
    assert(feed(&s, downlink, v1_open, 2) == TOUCH_IGNORE);
    assert(feed(&s, other, air_psk, 4) == TOUCH_HINT);
    assert(feed(&s, downlink, v1_open + 2, 2) == TOUCH_LOCK);
    assert(s.type == SC_TYPE_ESPTOUCH);
    assert(feed(&s, other, air_psk, COUNT(air_psk)) == TOUCH_IGNORE);
    assert(feed(&s, downlink, v1_open + 4, COUNT(v1_open) - 4) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_ESPTOUCH && s.event.token == 16 && !s.event.password[0]);

    s = (esptouch_t){.type = SC_TYPE_ESPTOUCH_AIRKISS};
    assert(feed(&s, downlink, v2_random, COUNT(v2_random)) != TOUCH_COMPLETE);
    assert(!s.direction && s.type == SC_TYPE_ESPTOUCH_AIRKISS);
    assert(feed(&s, uplink, v1_test, COUNT(v1_test)) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_ESPTOUCH && s.event.token == 30);
    s = v2_setup(test_key);
    assert(feed(&s, downlink, air_open, COUNT(air_open)) != TOUCH_COMPLETE);
    assert(!s.direction && s.type == SC_TYPE_ESPTOUCH_V2);
    assert(feed(&s, downlink, v2_random, COUNT(v2_random)) == TOUCH_COMPLETE);
    assert(s.event.type == SC_TYPE_ESPTOUCH_V2);
    puts("PASS SmartConfig combined selection, interleaved phones, locked sender and v2 isolation");
}
#endif

int main(void)
{
    v1();
    v2();
#ifdef CONFIG_CEDARMAC_AIRKISS
    airkiss();
    combined();
#endif
}
