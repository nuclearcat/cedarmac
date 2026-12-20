// SPDX-License-Identifier: MIT
#include "rx_dma.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static uint32_t empty_buffer(void)
{
    return DMA_OWNED | dma_counts(RX_BUFFER_SIZE, RX_BUFFER_SIZE);
}

void rx_queue_init(rx_queue_t *q)
{
    q->head = q->descriptors;
    q->tail = q->head + RX_POOL - 1;
    for (unsigned i = 0; i < RX_POOL; ++i) {
        mac_desc_t *d = &q->descriptors[i];
        d->buffer = q->data + i * RX_BUFFER_SIZE;
        d->next = d == q->tail ? NULL : d + 1;
        d->control = empty_buffer();
    }
}

bool rx_rearm(rx_queue_t *q, unsigned count)
{
    assert(count && count <= RX_POOL);
    mac_desc_t *first = q->head;
    mac_desc_t *end = first;
    for (unsigned i = 1; i < count; ++i) {
        end = end->next;
    }
    mac_desc_t *remaining = end->next;
    end->next = NULL;
    for (mac_desc_t *d = first; d; d = d->next) {
        d->control = empty_buffer();
    }
    // Publish the complete chain only after all ownership and length
    // fields are ready. One hardware refresh suffices for a split PPDU.
    atomic_thread_fence(memory_order_release);
    if (!remaining) {
        return true;
    }
    q->tail->next = first;
    q->head = remaining;
    q->tail = end;
    return false;
}

mac_desc_t *rx_successor(rx_queue_t *q, uintptr_t address)
{
    for (unsigned i = 0; i < RX_POOL; ++i) {
        mac_desc_t *d = &q->descriptors[i];
        if ((uintptr_t)d == address) {
            return d->next;
        }
    }
    return NULL;
}

unsigned rx_collect(rx_queue_t *q, uint8_t **bytes, size_t *len)
{
    *bytes = NULL;
    *len = 0;
    const mac_desc_t *first = q->head;
    const mac_desc_t *last = first;
    unsigned count = 1;
    while (last && !(last->control & DMA_END)) {
        if (count == RX_POOL) {
            return 0;
        }
        ++count;
        last = last->next;
    }
    if (!last) {
        return 0;
    }
    // The ESP32 can retain the owner bit on completed RX descriptors.
    atomic_thread_fence(memory_order_acquire);
    unsigned slot = first - q->descriptors;
    size_t start = slot * RX_BUFFER_SIZE;
    size_t total = 0;
    for (const mac_desc_t *d = first; ; d = d->next) {
        uint32_t word = d->control;
        unsigned size = word & DMA_CAPACITY_MASK;
        unsigned used = (word >> 12) & DMA_CAPACITY_MASK;
        if (d != &q->descriptors[slot] || d->buffer != q->data + slot * RX_BUFFER_SIZE ||
            !used || used > size || size > RX_BUFFER_SIZE || used > RX_DMA_MAX - total ||
            (d != last && used != RX_BUFFER_SIZE)) {
            return count;
        }
        total += used;
        if (d == last) {
            break;
        }
        if (++slot == RX_POOL) {
            slot = 0;
        }
    }
    // The ring is one array, so a split completion is already contiguous
    // unless it crosses the end. Copy just the wrapped suffix, never into
    // a descriptor the hardware might still own.
    size_t available = RX_ARENA_SIZE - start;
    if (total > available) {
        memcpy(q->data + RX_ARENA_SIZE, q->data, total - available);
    }
    *bytes = q->data + start;
    *len = total;
    return count;
}

static size_t aligned(size_t n)
{
    return (n + 3) & ~(size_t)3;
}

static unsigned wire_length(const uint8_t *status)
{
    return status[0] | ((status[1] & 15u) << 8);
}

bool rx_unpack(const uint8_t *bytes, size_t len, rx_member_t deliver)
{
    // Bits 28 and 29 of word zero report which filters accepted the
    // frame. A broadcast can match both interfaces.
#if defined(CONFIG_CEDARMAC_APSTA) || defined(CONFIG_CEDARMAC_IDF_API)
    const unsigned enabled = 3;
#else
    const unsigned enabled = 1;
#endif
    if (!bytes || len < RX_PREFIX + 4 || len > RX_MAX_PPDU) {
        return false;
    }
    if (!((bytes[3] >> 4) & enabled)) {
#ifdef CONFIG_CEDARMAC_PROMISCUOUS
        // A completion accepted only by the monitor is expected. Never
        // deliver it to the station or AP, even if monitoring just stopped.
        return (bytes[3] & 0x80) != 0;
#else
        return false;
#endif
    }
    rx_phy_t phy = {
        .rssi = (int)bytes[0] - 96,
        .interfaces = (bytes[3] >> 4) & enabled,
#ifdef CONFIG_CEDARMAC_LINK_QUALITY
        .legacy_rate = bytes[1] & 31,
#endif
        .ht = (bytes[1] >> 6) == 1, .mcs = bytes[4] & 0x7f, .wide = bytes[4] & 0x80,
        .aggregate = bytes[7] & 8, .short_gi = bytes[7] & 0x80,
    };
    const uint8_t *records = bytes + RX_PREFIX;
    size_t extent = len - RX_PREFIX;
    if (!phy.aggregate) {
        // The final status word precedes the frame. FCS and any verified
        // MIC or ICV are absent from the word-aligned DMA payload.
        unsigned wire = wire_length(records);
        // A legacy sleeping client retrieves a buffered frame with a
        // 16-byte PS-Poll. Its control header has no sequence field.
        if (!records[3] && wire == 20 && extent == 20 && records[4] == 0xa4) {
            deliver(phy, records + 4, wire, 0);
            return true;
        }
        if (records[3] || extent < 24 || wire < 24 || extent > aligned(wire)) {
            return false;
        }
        size_t removed = aligned(wire) - extent;
        if (removed && (!(records[5] & 0x40) || (removed != 4 && removed != 8))) {
            return false;
        }
        deliver(phy, records + 4, wire - removed, removed);
        return true;
    }

    // An aggregate shares one RX vector. Each MPDU has its own status
    // word. Hardware can filter members, so use the actual DMA extent.
    if (!phy.ht) {
        return false;
    }
    // Validate the entire completion before delivering its first MPDU.
    for (unsigned pass = 0; pass < 2; ++pass) {
        size_t pos = 0;
        for (unsigned i = 0; pos < extent; ++i) {
            if (i >= 64 || extent - pos < 4 + 26) {
                return false;
            }
            const uint8_t *status = records + pos;
            const uint8_t *frame = status + 4;
            unsigned wire = wire_length(status);
            unsigned removed = (frame[1] & 0x40) ? 8 : 0;
            if (wire < 4 + 26 + removed || aligned(wire - removed) > extent - pos) {
                return false;
            }
            if (pass && !status[3] && frame[0] == 0x88) {
                deliver(phy, frame, wire - removed, removed);
            }
            pos += aligned(wire - removed);
        }
    }
    return true;
}
