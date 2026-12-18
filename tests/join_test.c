// SPDX-License-Identifier: MIT
#include "station.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const uint8_t local[6] = {2, 1, 2, 3, 4, 5};
static const uint8_t ap[6] = {2, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
static const uint8_t all[6] = {255, 255, 255, 255, 255, 255};
static const uint8_t elements[] = {0, 3, 'l', 'a', 'b', 3, 1, 6};

static void header(uint8_t *p, uint8_t type, const uint8_t addr[6])
{
    memset(p, 0, 36);
    p[0] = type;
    memcpy(p + 4, addr, 6);
    memcpy(p + 10, ap, 6);
    memcpy(p + 16, ap, 6);
}

static void beacon(uint8_t *p)
{
    header(p, 0x80, all);
    p[32] = 100;
    p[34] = 1;
    memcpy(p + 36, elements, sizeof(elements));
}

static void ignored(station_t *s, const uint8_t *p, size_t len)
{
    uint8_t before[sizeof(*s)];
    memcpy(before, s, sizeof(before));
    assert(sta_receive(s, p, len + STA_FCS, 12) == STA_IDLE);
    assert(!memcmp(before, s, sizeof(before)));
}

static void offers(void)
{
    station_t s;
    uint8_t frame[320] = {0};
    assert(!sta_init(&s, all, "lab", 6));
    assert(!sta_init(&s, (const uint8_t[6]){0}, "lab", 6));
    assert(!sta_init(&s, local, NULL, 6));
    assert(sta_init(&s, local, "lab", 6));
    beacon(frame);
    ignored(&s, frame, 44); // no channel tuned yet
    assert(sta_tick(&s, 0) == STA_TUNE);
    memcpy(frame + 10, local, 6);
    memcpy(frame + 16, local, 6);
    ignored(&s, frame, 44);
    beacon(frame);
    const uint8_t bad[][12] = {
        {0, 3, 'l', 'a', 'b'}, {3, 1, 6}, {61, 1, 6}, {48, 0, 48, 0},
        {244, 0, 244, 0}, {221, 4, 0, 80, 242, 1, 221, 4, 0, 80, 242, 1},
    };
    const unsigned sizes[] = {5, 3, 3, 4, 4, 12};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        memcpy(frame + 44, bad[i], sizes[i]);
        ignored(&s, frame, 44 + sizes[i]);
    }
    frame[44] = 61;
    frame[45] = 22;
    frame[46] = 7;
    ignored(&s, frame, 68);
    frame[44] = 202; // Unknown, well-formed tags are legal.
    frame[45] = 255;
    for (unsigned i = 1; i < 257; ++i) {
        ignored(&s, frame, 44 + i);
    }
    assert(sta_receive(&s, frame, 44 + 257 + STA_FCS, 20) == STA_FOUND);
    assert(s.phase == STA_AUTHENTICATING && !s.attempts && s.beacon_interval_tu == 100);
    puts("PASS  Beacon element boundaries, duplicate security and channel tags, valid unknown tags");
}

static void responses(void)
{
    station_t s;
    uint8_t request[STA_MAX_TX];
    uint8_t storage[321] = {0};
    uint8_t *p = storage + 1;
    assert(sta_init(&s, local, "lab", 6) && sta_tick(&s, 0) == STA_TUNE);
    assert(s.listen_interval == 10);
    s.listen_interval = 0x102;
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 1) == STA_FOUND);
    header(p, 0xb0, local);
    p[26] = 2;
    ignored(&s, p, 30); // request not sent
    assert(sta_tick(&s, 1) == STA_SEND_REQUEST);
    p[26] = 1;
    ignored(&s, p, 30);
    p[26] = 2;
    p[24] = 1;
    ignored(&s, p, 30);
    p[24] = 0;
    ignored(&s, p, 31);
    p[0] = 0x10;
    ignored(&s, p, 30); // wrong association phase
    p[0] = 0xb0;
    assert(sta_receive(&s, p, 30 + STA_FCS, 12) == STA_IDLE && s.phase == STA_ASSOCIATING);
    header(p, 0x10, local);
    p[28] = 0xd7;
    p[29] = 0xc7;
    ignored(&s, p, 30);
    assert(sta_tick(&s, 12) == STA_SEND_REQUEST);
    assert(sta_request(&s, request) == 53 && request[26] == 2 && request[27] == 1);
    station_t invalid = s;
    invalid.listen_interval = 0;
    assert(!sta_request(&invalid, request));
    const unsigned offsets[] = {4, 10, 16, 22};
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        p[offsets[i]] ^= 1;
        ignored(&s, p, 30);
        p[offsets[i]] ^= 1;
    }
    const uint8_t flags[] = {1, 2, 4, 64, 128};
    for (unsigned i = 0; i < sizeof(flags); ++i) {
        p[1] = flags[i];
        ignored(&s, p, 30);
    }
    p[1] = 0;
    memcpy(p + 30, "\0\3foo", 5);
    ignored(&s, p, 35);
    p[30] = 201;
    p[31] = 255;
    for (unsigned i = 1; i < 257; ++i) {
        ignored(&s, p, 30 + i);
    }
    assert(sta_receive(&s, p, 30 + 257 + STA_FCS, 20) == STA_CONNECTED);
    assert(s.aid == 2007 && !s.attempts);
    ignored(&s, p, 30);
    header(p, 0xc0, all);
    p[24] = 7;
    p[10] ^= 1;
    ignored(&s, p, 26);
    p[10] ^= 1;
    assert(sta_receive(&s, p, 26 + STA_FCS, 30) == STA_DISCONNECTED);
    assert(s.reason == 7 && !s.aid && !s.beacon_interval_tu && s.tx_epoch == 1);
    assert(sta_tick(&s, 30) == STA_TUNE);
    beacon(p);
    assert(sta_receive(&s, p, 44 + STA_FCS, 31) == STA_FOUND);
    assert(!s.reason && sta_tick(&s, 31) == STA_SEND_REQUEST);
    header(p, 0xb0, local);
    p[26] = 2;
    assert(sta_receive(&s, p, 30 + STA_FCS, 32) == STA_IDLE);
    assert(sta_tick(&s, 32) == STA_SEND_REQUEST);
    assert(sta_request(&s, request) == 53 && request[26] == 2 && request[27] == 1);
    puts("PASS  Association and reconnect advertise the same little-endian listen interval");
    puts("PASS  Join phase ordering, responder identity, truncated replies and fresh reconnect state");
}

int main(void)
{
    offers();
    responses();
}
