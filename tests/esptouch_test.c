// SPDX-License-Identifier: MIT
#include "esptouch.h"
#include "esptouch_vectors.h"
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

int main(void)
{
    v1();
}
