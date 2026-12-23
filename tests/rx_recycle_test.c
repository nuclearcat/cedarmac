// SPDX-License-Identifier: MIT
// Drive receive recycling against a simulated refresh handshake.
#include <assert.h>
#include <stdio.h>
#include "esp32_radio.h"

wmac_t test_mac;
static rx_queue_t queue;
static bool stuck, busy, paused;
static unsigned pauses;

bool esp32_radio_wait(unsigned offset, uint32_t mask, uint32_t expected)
{
    assert(offset == WMAC_RX_CONTROL && mask == WMAC_RX_REFRESH && !expected);
    assert(WMAC_REG(&test_mac, offset) & mask);
    if (!stuck) {
        WMAC_REG(&test_mac, offset) &= ~mask;
    }
    return !stuck;
}

bool esp32_radio_pause(void)
{
    // Stop reception before touching descriptors the MAC still owns.
    assert(!(WMAC_REG(&test_mac, WMAC_RX_CONTROL) & WMAC_RX_ENABLE));
    paused = true;
    ++pauses;
    return !busy;
}

void esp32_radio_resume(void)
{
    assert(paused && WMAC_REG(&test_mac, WMAC_RX_BASE) == (uint32_t)(uintptr_t)queue.head);
    paused = false;
}

static void complete(unsigned count)
{
    mac_desc_t *d = queue.head;
    for (unsigned i = 0; i < count; ++i, d = d->next) {
        d->control = DMA_END;
    }
}

static void intact(void)
{
    unsigned count = 0;
    for (mac_desc_t *d = queue.head; d; d = d->next) {
        assert((d->control & DMA_OWNED) && !(d->control & DMA_END));
        assert(++count <= RX_POOL);
        assert(d->next || d == queue.tail);
    }
    assert(count == RX_POOL);
    assert(!paused && (WMAC_REG(&test_mac, WMAC_RX_CONTROL) & WMAC_RX_ENABLE));
}

int main(void)
{
    rx_queue_init(&queue);
    WMAC_REG(&test_mac, WMAC_RX_CONTROL) = WMAC_RX_ENABLE;
    complete(2);
    assert(esp32_radio_recycle(&queue, 1) == ESP_OK && !pauses);
    assert(queue.head == queue.descriptors + 1);

    // A transient stall drops completed frames and rebuilds the ring.
    for (unsigned cycle = 0; cycle < 3 * RX_RESTART_LIMIT; ++cycle) {
        stuck = true;
        busy = cycle & 1;
        complete(2);
        assert(esp32_radio_recycle(&queue, 1) == ESP_OK && pauses == cycle + 1);
        assert(queue.head == queue.descriptors);
        assert(!(WMAC_REG(&test_mac, WMAC_RX_CONTROL) & WMAC_RX_REFRESH));
        intact();
        uint8_t *bytes;
        size_t len;
        assert(!rx_collect(&queue, &bytes, &len));
        stuck = false;
        complete(1);
        assert(esp32_radio_recycle(&queue, 1) == ESP_OK);
        intact();
    }

    // A receiver that never answers again is still reported.
    stuck = true;
    for (unsigned i = 0; i < RX_RESTART_LIMIT; ++i) {
        complete(1);
        assert(esp32_radio_recycle(&queue, 1) == ESP_OK);
    }
    complete(1);
    assert(esp32_radio_recycle(&queue, 1) == ESP_ERR_TIMEOUT);
    puts("PASS  RX refresh stalls restart the receiver, with a bound on repeated failures");
}
