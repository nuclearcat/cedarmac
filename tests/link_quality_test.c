// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "link_quality.h"
#include "rx_dma.h"
#include "tx_control.h"

static cedarmac_link_quality_t q;

static void received(rx_phy_t phy, const uint8_t *f, size_t n, size_t stripped)
{
    assert(n == 40 && !stripped && f[0] == 8);
    link_rx(&q, phy, (int64_t)UINT32_MAX + 1);
}

int main(void)
{
    uint8_t raw[RX_PREFIX + 40] = {[3] = 0x10, [RX_PREFIX] = 40, [RX_PREFIX + 4] = 8};
    const uint16_t speeds[] = {10, 20, 55, 110, 0, 20, 55, 110, 480, 240, 120, 60, 540, 360, 180, 90};
    for (unsigned i = 0; i < 16; ++i) {
        raw[1] = i;
        assert(rx_unpack(raw, sizeof(raw), received));
        assert(q.rx.rate_100kbps == speeds[i] && !q.rx.ht && !q.rx.wide && !q.rx.short_gi);
        assert(q.rx.time_us == (speeds[i] ? (int64_t)UINT32_MAX + 1 : 0));
    }
    raw[1] = 0x40;
    raw[4] = 0x87;
    raw[7] = 0x80;
    assert(rx_unpack(raw, sizeof(raw), received));
    assert(q.rx.ht && q.rx.mcs == 7 && q.rx.wide && q.rx.short_gi && q.rx.rate_100kbps == 1500);
    raw[4] = 8; // Unsupported MCS must not wrap around to MCS 0.
    assert(rx_unpack(raw, sizeof(raw), received));
    assert(!q.rx.time_us && !q.rx.rate_100kbps && !q.tx.time_us && q.rx_frames == 18);
    puts("PASS  Live RX rate from DMA for CCK, OFDM, HT40 short GI and unknown MCS");

    // Four members, three ACKed on the first attempt. Only a successful
    // retry can replace the previous acknowledged rate.
    link_tx(&q, TX_HT + 7, false, 0, 3, 0, 50);
    assert(q.tx.time_us == 50 && q.tx.rate_100kbps == 650 && q.tx.ht && q.tx.mcs == 7);
    link_tx(&q, 0, false, 4, 0, 1, 51);
    assert(q.tx.time_us == 50 && q.tx_acked == 3 && q.tx_failed == 1 && q.tx_retries == 4);
    link_tx(&q, TX_HT + 8, true, 1, 4, 0, 52);
    assert(q.tx.rate_100kbps == 150 && q.tx.wide && q.tx.short_gi && q.tx.mcs == 0);
    link_tx(&q, TX_OFDM_6, true, 2, 1, 0, 53);
    assert(q.tx_acked == 8 && q.tx_retries == 10 && q.tx_failed == 1);
    assert(q.tx.time_us == 53 && !q.tx.wide && !q.tx.ht && q.tx.rate_100kbps == 60);
    puts("PASS  Last acknowledged unicast rate, partial Block ACK, retries and final loss");
}
