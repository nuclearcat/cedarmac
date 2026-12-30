// SPDX-License-Identifier: MIT
#include "monitor.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const monitor_t router = {.local = {2, 1, 2, 3, 4, 5}, .peer = {2, 6, 7, 8, 9, 10}};
static const monitor_t board = {.local = {2, 6, 7, 8, 9, 10}, .peer = {2, 1, 2, 3, 4, 5}};

static void exchange(void)
{
    uint8_t packet[MONITOR_TX + 1], data[NOW_MAX_DATA];
    uint8_t *p = packet + 1; // Deliberately unaligned.
    now_message_t msg;
    monitor_t rx = board, tx = router;
    for (unsigned i = 0; i < sizeof(data); ++i) {
        data[i] = i ^ (i >> 8);
    }
    assert(!monitor_encode(&tx, p, 0, data, 0));
    assert(!monitor_encode(&tx, p, 0, data, sizeof(data) + 1));
    for (unsigned i = 1; i <= sizeof(data); ++i) {
        size_t n = monitor_encode(&tx, p, i, data, i);
        assert(n == 10 + 32 + i + 7 * ((i + 249) / 250));
        assert(!memcmp(p, (uint8_t[]){0, 0, 10, 0, 4, 0, 2, 0, 2, 3}, 10));
        assert(!monitor_receive(&tx, p, n, &msg)); // Local transmit copy.
        assert(monitor_receive(&rx, p, n, &msg));
        assert(msg.len == i && msg.random == i && !memcmp(msg.data, data, i));
        p[11] |= 8;
        assert(!monitor_receive(&rx, p, n, &msg));
    }
    // Retransmissions may arrive out of order. Suppress only recent tokens.
    size_t n = monitor_encode(&tx, p, NOW_MAX_DATA - 31, data, 1);
    assert(!monitor_receive(&rx, p, n, &msg));
    n = monitor_encode(&tx, p, NOW_MAX_DATA - 32, data, 1);
    assert(monitor_receive(&rx, p, n, &msg));
    puts("PASS  ESP-NOW monitor unicast, all v2 lengths, local TX and delayed retries");
}

static void receive(void)
{
    // A second present word, four padding bytes, TSFT, Flags, packet, FCS.
    uint8_t p[25 + NOW_FRAME + 4] = {0, 0, 25, 0, 3, 0, 0, 0x80, [24] = 0x10};
    uint8_t *f = p + 25;
    const uint8_t data[] = {0, 0x80, 0xff};
    size_t n = 25 + now_encode(f, NOW_FRAME, board.local, router.local, now_oui, 0,
                               data, sizeof(data)) + 4;
    monitor_t rx = router;
    now_message_t msg;
    for (size_t len = 0; len < n; ++len) {
        assert(!monitor_receive(&rx, p, len, &msg));
    }
    // Reject a malformed radiotap header, failed checksum, protected
    // message, wrong destination or peer, and malformed ESP-NOW body.
    const struct { unsigned at; uint8_t bits; } changes[] = {
        {0, 1}, {2, 25}, {2, 1}, {3, 1}, {24, 0x40}, {24, 0x10},
        {25 + 1, 0x40}, {25 + 4, 2}, {25 + 10, 2}, {25 + 24, 1}, {25 + 37, 1},
    };
    for (unsigned i = 0; i < sizeof(changes) / sizeof(changes[0]); ++i) {
        p[changes[i].at] ^= changes[i].bits;
        assert(!monitor_receive(&rx, p, n, &msg));
        p[changes[i].at] ^= changes[i].bits;
    }
    assert(monitor_receive(&rx, p, n, &msg));
    assert(msg.len == sizeof(data) && !memcmp(msg.data, data, sizeof(data)));
    assert(!monitor_receive(&rx, p, n, &msg));
    f[28] = 1;
    f[38] = 1;
    assert(monitor_receive(&rx, p, n, &msg) && msg.version == 1);
    puts("PASS  Radiotap extended bitmap, TSFT padding, FCS, truncation and ESP-NOW peer filter");
}

int main(void)
{
    exchange();
    receive();
}
