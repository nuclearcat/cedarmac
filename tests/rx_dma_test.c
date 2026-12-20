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

// Model the hardware's packed writes, including owner bits retained at EOF.
static unsigned fill_from(mac_desc_t *first, const uint8_t *raw, size_t total)
{
    unsigned count = 0;
    for (mac_desc_t *d = first; total; d = d->next) {
        assert(d && dma_idle(d));
        size_t n = total > RX_BUFFER_SIZE ? RX_BUFFER_SIZE : total;
        memcpy(d->buffer, raw, n);
        total -= n;
        raw += n;
        d->control = DMA_OWNED | dma_counts(RX_BUFFER_SIZE, n) | (total ? 0 : DMA_END);
        ++count;
    }
    return count;
}

static unsigned fill(rx_queue_t *q, const uint8_t *raw, size_t total)
{
    return fill_from(q->head, raw, total);
}

static void pending_burst(void)
{
    uint8_t first[RX_DMA_MAX], next[RX_DMA_MAX], *bytes;
    size_t len;
    memset(first, 0x31, sizeof(first));
    memset(next, 0xd2, sizeof(next));
    for (unsigned start = 0; start < RX_POOL; ++start) {
        rx_queue_t q;
        rx_queue_init(&q);
        if (start) {
            assert(!rx_rearm(&q, start));
        }
        unsigned used = fill(&q, first, sizeof(first));
        assert(used == RX_MAX_SLOTS && used < RX_POOL);
        mac_desc_t *pending = q.head;
        for (unsigned i = 0; i < used; ++i) {
            pending = pending->next;
        }
        // With a small ring the radio can reach the old tail partway
        // through the next receive. Append the consumed chain, resume
        // from the old tail and keep the partial completion intact.
        mac_desc_t *old_tail = q.tail;
        unsigned spare = RX_POOL - used;
        bool partial = spare < used;
        size_t prefix = partial ? spare * RX_BUFFER_SIZE : sizeof(next);
        assert(fill_from(pending, next, prefix) == (partial ? spare : used));
        if (partial) {
            old_tail->control &= ~DMA_END;
        }
        assert(rx_collect(&q, &bytes, &len) == used && len == sizeof(first));
        assert(!memcmp(bytes, first, len));
        assert(!rx_rearm(&q, used) && q.head == pending);
        if (partial) {
            assert(!rx_collect(&q, &bytes, &len) && !bytes && !len);
            mac_desc_t *resume = rx_successor(&q, (uintptr_t)old_tail);
            assert(resume && fill_from(resume, next + prefix, sizeof(next) - prefix) == used - spare);
        }
        assert(rx_collect(&q, &bytes, &len) == used && len == sizeof(next));
        assert(!memcmp(bytes, next, len));
        assert(!rx_rearm(&q, used));
        assert(!rx_collect(&q, &bytes, &len) && !bytes && !len);
    }
    printf("PASS  Back-to-back maximum bursts at all positions with %u RX buffers\n", RX_POOL);
}

static void open_burst(void)
{
    _Static_assert(OPEN_TOTAL <= (unsigned)RX_MAX_PPDU, "eight unencrypted members");
    uint8_t raw[RX_MAX_PPDU + 4] = {0};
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
    rx_queue_t q;
    rx_queue_init(&q);
    uint8_t *buf;
    size_t len;
    unsigned count = fill(&q, raw, OPEN_TOTAL);
    assert(count > 2 && rx_collect(&q, &buf, &len) == count);
    assert(buf == q.head->buffer && len == OPEN_TOTAL);
    received = 0;
    assert(rx_unpack(buf, len, accept_open) && received == 8);
    rx_rearm(&q, count);
    count = fill(&q, raw, sizeof(raw));
    assert(rx_collect(&q, &buf, &len) == count && !buf && !len);
    puts("PASS  Open A-MPDU in place across descriptors, maximum length and oversize rejection");
}

static void wrap(void)
{
    uint8_t raw[RX_DMA_MAX], *bytes;
    size_t len;
    for (size_t i = 0; i < sizeof(raw); ++i) {
        raw[i] = i ^ (i >> 8);
    }
    for (unsigned start = 0; start < RX_POOL; ++start) {
        rx_queue_t q;
        rx_queue_init(&q);
        if (start) {
            assert(!rx_rearm(&q, start));
        }
        for (size_t total = 1; total <= sizeof(raw); ++total) {
            memset(q.data, 0xa5, sizeof(q.data));
            unsigned count = fill(&q, raw, total);
            assert(rx_collect(&q, &bytes, &len) == count && len == total);
            assert(bytes == q.head->buffer && !memcmp(bytes, raw, total));
            size_t end = start * RX_BUFFER_SIZE + total;
            size_t wrapped = end > RX_ARENA_SIZE ? end - RX_ARENA_SIZE : 0;
            assert(!memcmp(q.data, raw + total - wrapped, wrapped));
            if (wrapped) {
                assert(q.data[wrapped] == 0xa5);
            }
            if (end < sizeof(q.data)) {
                assert(q.data[end] == 0xa5);
            }
            // Reinitialize at the same start without rotating the test case.
            rx_queue_init(&q);
            if (start) {
                rx_rearm(&q, start);
            }
        }
    }
    puts("PASS  Every completion length and starting slot, including a maximum wrap at the last slot");
}

static void recycle(void)
{
    rx_queue_t q;
    rx_queue_init(&q);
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
        assert(rx_collect(&q, &bytes, &len) == count);
        assert((bytes != NULL) == (count * RX_BUFFER_SIZE <= RX_DMA_MAX));
        assert(rx_rearm(&q, count) == (count == RX_POOL));
        index = (index + count) % RX_POOL;
        d = q.head;
        for (unsigned i = 0; i < RX_POOL; ++i, d = d->next) {
            unsigned slot = (index + i) % RX_POOL;
            assert(d == &q.descriptors[slot] && d->buffer == q.data + slot * RX_BUFFER_SIZE);
            assert(dma_idle(d) && d->control == (DMA_OWNED | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE)));
            assert(rx_successor(&q, (uintptr_t)d) == d->next);
            assert((d == q.tail) == (i == RX_POOL - 1));
        }
        assert(!d && !rx_successor(&q, (uintptr_t)q.head + 1));
    }
    uint8_t *bytes;
    size_t len;
    q.tail->next = q.head;
    assert(!rx_collect(&q, &bytes, &len));
    q.tail->next = NULL;
    q.head->control = DMA_END | dma_counts(20, 21);
    assert(rx_collect(&q, &bytes, &len) == 1 && !bytes && !len);
    q.head->control = DMA_END | dma_counts(20, 0);
    assert(rx_collect(&q, &bytes, &len) == 1 && !bytes && !len);
    q.head->control = DMA_END | dma_counts(RX_BUFFER_SIZE + 1, RX_BUFFER_SIZE);
    assert(rx_collect(&q, &bytes, &len) == 1 && !bytes && !len);
    q.head->control = DMA_END | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE);
    q.head->buffer = q.head->next->buffer;
    assert(rx_collect(&q, &bytes, &len) == 1 && !bytes);
    q.head->buffer = NULL;
    assert(rx_collect(&q, &bytes, &len) == 1 && !bytes && !len);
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
    // Replay the four-member burst that stalled RX on the ESP32-PICO-D4.
    _Static_assert(TOTAL == 5128, "observed DMA length");
    uint8_t raw[TOTAL + 4] = {0};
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
    rx_queue_t q;
    rx_queue_init(&q);
    unsigned count = fill(&q, raw, TOTAL);
    uint8_t *buf;
    size_t len;
    q.descriptors[count - 1].control &= ~DMA_END;
    assert(rx_collect(&q, &buf, &len) == 0 && !buf);
    q.descriptors[count - 1].control |= DMA_END;
    assert(rx_collect(&q, &buf, &len) == count && buf == q.data && len == TOTAL);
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
    buf[9] = 5;
    assert(rx_unpack(buf, TOTAL, accept) && received == 15);
    received = 0;
    assert(!rx_unpack(raw, TOTAL + 4, accept) && !received);
    buf[RX_PREFIX + 2 * MEMBER + 3] = 1; // integrity failure in one member
    assert(rx_unpack(buf, TOTAL, accept) && received == 11);
    received = 0;
    buf[RX_PREFIX + 3 * MEMBER + 1] = 0xff;
    assert(!rx_unpack(buf, TOTAL, accept) && !received);
    q.head->control -= 1u << 12;
    assert(rx_collect(&q, &buf, &len) == count && !buf && !len);
    q.head->control = dma_counts(RX_BUFFER_SIZE - 4, RX_BUFFER_SIZE - 4);
    assert(rx_collect(&q, &buf, &len) == count && !buf && !len);
    rx_rearm(&q, count);
    raw[7] &= ~8;
    raw[9] = 0;
    assert(fill(&q, raw, RX_PREFIX + MEMBER) == 1);
    assert(rx_collect(&q, &buf, &len) == 1 && buf == q.head->buffer);
    assert(rx_unpack(buf, len, accept) && received == 1);
    assert(!rx_unpack(buf, len - 4, accept));
    puts("PASS  ESP32 split DMA burst, EOF, packed members, truncation and per-MPDU integrity");
    open_burst();
    wrap();
    pending_burst();
    recycle();
    legacy();
}
