// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rx_dma.h"

enum { WIRE = 1282, MEMBER = 1276, TOTAL = RX_PREFIX + 4 * MEMBER };
static unsigned received;

static void accept(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    assert(phy.ht && phy.mcs == 7 && phy.wide && phy.short_gi);
    assert(len == WIRE - 8 && stripped == 8 && f[0] == 0x88 && f[1] == 0x42);
    assert(f[22] == f[len - 5]);
    received |= 1u << f[22];
}

enum { OPEN_MEMBER = 1016, OPEN_TOTAL = RX_PREFIX + 8 * OPEN_MEMBER };

static void accept_open(rx_phy_t phy, const uint8_t *f,
                        size_t len, size_t stripped)
{
    assert(phy.ht && phy.aggregate && phy.mcs == 5 && !phy.wide && !phy.short_gi);
    assert(phy.rssi == -51);
    assert(len == OPEN_MEMBER && !stripped && f[0] == 0x88 && f[1] == 2);
    assert(f[22] == received && f[len - 5] == received);
    ++received;
}

static void three_descriptors(void)
{
    _Static_assert(OPEN_TOTAL > 2 * RX_BUFFER_SIZE && OPEN_TOTAL <= (unsigned)RX_MAX_PPDU,
                   "an unencrypted burst may need a third descriptor");
    uint8_t raw[RX_MAX_PPDU + 4] = {0}, joined[RX_MAX_PPDU];
    raw[0] = 45;
    raw[1] = 0x40;
    raw[3] = 0x10;
    raw[4] = 5;
    raw[7] = 8;
    raw[9] = 8;
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t *word = raw + RX_PREFIX + i * OPEN_MEMBER;
        word[0] = OPEN_MEMBER & 255;
        word[1] = OPEN_MEMBER >> 8;
        word[4] = 0x88;
        word[5] = 2;
        word[4 + 22] = word[OPEN_MEMBER - 1] = i;
    }
    mac_desc_t items[3];
    for (unsigned i = 0; i < 3; ++i) {
        items[i] = (mac_desc_t){
            .buffer = raw + i * RX_BUFFER_SIZE,
            .control = DMA_OWNED | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE),
            .next = i == 2 ? NULL : items + i + 1,
        };
    }
    uint8_t *buf;
    size_t len;
    assert(!rx_collect(items, joined, &buf, &len));
    items[2].control = DMA_END | DMA_OWNED | dma_counts(RX_BUFFER_SIZE, OPEN_TOTAL - 2 * RX_BUFFER_SIZE);
    assert(rx_collect(items, joined, &buf, &len) == 3 && buf == joined && len == OPEN_TOTAL);
    received = 0;
    assert(rx_unpack(buf, len, accept_open) && received == 8);
    items[2].control = DMA_END | dma_counts(RX_BUFFER_SIZE, RX_MAX_PPDU - 2 * RX_BUFFER_SIZE + 4);
    assert(rx_collect(items, joined, &buf, &len) == 3 && !buf);
    puts("PASS  Open A-MPDU across three descriptors, unfinished tail and oversized completion");
}

static void recycle(void)
{
    static uint8_t storage[RX_POOL][RX_BUFFER_SIZE];
    uint8_t scratch[RX_MAX_PPDU];
    rx_queue_t q;
    rx_queue_init(&q, storage);
    assert(q.head == q.descriptors && q.tail == q.head + RX_POOL - 1);
    assert(dma_counts(0x123, 0x456) == 0x00456123);
    unsigned index = 0;
    for (unsigned k = 0; k < 8 * RX_POOL; ++k) {
        unsigned count = k % RX_POOL + 1;
        mac_desc_t *d = q.head;
        for (unsigned i = 0; i < count; ++i, d = d->next) {
            d->control = dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE);
            if (i + 1 == count) {
                d->control |= DMA_END;
            }
            assert(!dma_idle(d));
        }
        uint8_t *bytes;
        size_t len;
        assert(rx_collect(q.head, scratch, &bytes, &len) == count);
        assert((bytes != NULL) == (count <= 2));
        assert(rx_rearm(&q, count) == (count == RX_POOL));
        index = (index + count) % RX_POOL;
        d = q.head;
        for (unsigned i = 0; i < RX_POOL; ++i, d = d->next) {
            unsigned slot = (index + i) % RX_POOL;
            assert(d == &q.descriptors[slot] && d->buffer == storage[slot]);
            assert(dma_idle(d) && d->control == (DMA_OWNED | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE)));
            assert(rx_successor(&q, (uintptr_t)d) == d->next);
            assert((d == q.tail) == (i == RX_POOL - 1));
        }
        assert(!d && !rx_successor(&q, (uintptr_t)q.head + 1));
    }
    uint8_t *bytes;
    size_t len;
    q.tail->next = q.head;
    assert(!rx_collect(q.head, scratch, &bytes, &len));
    q.tail->next = NULL;
    q.head->control = DMA_END | dma_counts(20, 21);
    assert(rx_collect(q.head, scratch, &bytes, &len) == 1 && !bytes && !len);
    q.head->control = DMA_END | dma_counts(20, 0);
    assert(rx_collect(q.head, scratch, &bytes, &len) == 1 && !bytes && !len);
    q.head->control = DMA_END | dma_counts(20, 20);
    q.head->buffer = NULL;
    assert(rx_collect(q.head, scratch, &bytes, &len) == 1 && !bytes && !len);
    puts("PASS  RX queue rotation, exhausted list, bad descriptor, foreign address and cycle");
}

static void accept_bar(rx_phy_t phy, const uint8_t *f, size_t len, size_t stripped)
{
    assert(!phy.ht && !phy.aggregate && !stripped && len == 24);
    assert(f[0] == 0x84 && f[19] == 0xee);
    ++received;
}

static void legacy(void)
{
    uint8_t memory[1 + RX_PREFIX + 24] = {0};
    uint8_t *p = memory + 1;
    size_t n = sizeof(memory) - 1;
    p[3] = 0x10;
    p[24] = 24;
    p[25] = 0xf0; // upper nibble is not part of the length
    p[28] = 0x84;
    p[n - 1] = 0xee;
    received = 0;
    assert(rx_unpack(p, n, accept_bar));
    p[3] = 0x20;
    assert(!rx_unpack(p, n, accept_bar));
    p[3] = 0x10;
    p[7] = 8;
    assert(!rx_unpack(p, n, accept_bar));
    p[7] = 0;
    p[27] = 1;
    assert(!rx_unpack(p, n, accept_bar));
    p[27] = 0;
    // A truncated clear frame has no MIC or ICV to account for the
    // missing bytes. It must never reach the station or AP.
    p[28] = 0x08;
    p[24] = 28;
    assert(!rx_unpack(p, n, accept_bar));
    p[24] = 32;
    assert(!rx_unpack(p, n, accept_bar));
    assert(received == 1);
    puts("PASS  Unaligned legacy RX vector, Block ACK request, interface and status checks");
}

int main(void)
{
    // The four-member burst that stalled RX on the ESP32-PICO-D4. Only
    // the second descriptor has EOF. Both retain the hardware owner bit.
    _Static_assert(TOTAL == 3936 + 1192, "observed DMA split");
    uint8_t raw[TOTAL + 4] = {0}, joined[RX_MAX_PPDU];
    raw[1] = 0x40;
    raw[3] = 0x10;
    raw[4] = 0x87;
    raw[7] = 0x88;
    raw[9] = 4;
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t *member = raw + RX_PREFIX + i * MEMBER;
        member[0] = WIRE & 255;
        member[1] = WIRE >> 8;
        member[4] = 0x88;
        member[5] = 0x42;
        member[4 + 22] = member[WIRE - 8 - 1] = i;
    }
    mac_desc_t last = {
        .control = DMA_OWNED | dma_counts(RX_BUFFER_SIZE, 1192), .buffer = raw + RX_BUFFER_SIZE,
    };
    mac_desc_t first = {
        .control = DMA_OWNED | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE),
        .buffer = raw, .next = &last,
    };
    uint8_t *buf;
    size_t len;
    assert(rx_collect(&first, joined, &buf, &len) == 0 && !buf);
    last.control |= DMA_END;
    assert(rx_collect(&first, joined, &buf, &len) == 2 && buf == joined && len == TOTAL);
    assert(!memcmp(buf, raw, len));
    assert(rx_unpack(buf, len, accept) && received == 15);
    received = 0;
    for (unsigned i = 0; i < len; ++i) {
        received = 0;
        bool complete = i > RX_PREFIX && (i - RX_PREFIX) % MEMBER == 0;
        assert(rx_unpack(buf, i, accept) == complete);
        unsigned frames = complete ? (i - RX_PREFIX) / MEMBER : 0;
        assert(received == (1u << frames) - 1);
    }
    // The AP sent five members, only four were written into the DMA ring.
    joined[9] = 5;
    assert(rx_unpack(joined, TOTAL, accept) && received == 15);
    received = 0;
    assert(!rx_unpack(raw, TOTAL + 4, accept) && !received);
    joined[RX_PREFIX + 2 * MEMBER + 3] = 1; // integrity failure in one member
    assert(rx_unpack(joined, TOTAL, accept) && received == 11);
    received = 0;
    joined[RX_PREFIX + 3 * MEMBER + 1] = 0xff;
    assert(!rx_unpack(joined, TOTAL, accept) && !received);
    first.control -= 1u << 12;
    assert(rx_collect(&first, joined, &buf, &len) == 2 && !buf);
    first.control = DMA_END | dma_counts(RX_BUFFER_SIZE, RX_PREFIX + MEMBER);
    raw[7] &= ~8;
    raw[9] = 0;
    assert(rx_collect(&first, joined, &buf, &len) == 1 && buf == raw);
    assert(rx_unpack(buf, len, accept) && received == 1);
    assert(!rx_unpack(buf, len - 4, accept));
    puts("PASS  ESP32 split DMA burst, EOF, packed members, truncation and per-MPDU integrity");
    three_descriptors();
    recycle();
    legacy();
}
