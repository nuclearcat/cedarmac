// SPDX-License-Identifier: MIT
#include "link_quality.h"
#include "tx_control.h"

static cedarmac_link_rate_t sample(uint8_t rate, bool wide, int64_t now)
{
    // Short-preamble CCK codes 5, 6 and 7 carry the same bit rates as
    // long-preamble codes 1, 2 and 3.
    if (rate >= 5 && rate <= 7) {
        rate -= 4;
    }
    unsigned speed = tx_tenths_mbps(rate, wide);
    if (!speed) {
        return (cedarmac_link_rate_t){0};
    }
    bool ht = rate >= TX_HT;
    return (cedarmac_link_rate_t){
        .time_us = now, .rate_100kbps = speed, .ht = ht,
        .mcs = ht ? rate & 7 : 0, .wide = ht && wide, .short_gi = ht && (rate & 8),
    };
}

void link_rx(cedarmac_link_quality_t *link, rx_phy_t phy, int64_t now)
{
    ++link->rx_frames;
    uint8_t code = phy.legacy_rate;
    if (phy.ht) {
        code = phy.mcs < 8 ? TX_HT + phy.mcs + (phy.short_gi ? 8 : 0) : UINT8_MAX;
    } else if (code >= TX_HT) {
        code = UINT8_MAX;
    }
    link->rx = sample(code, phy.wide, now);
}

void link_tx(cedarmac_link_quality_t *link, uint8_t rate, bool wide, unsigned retries,
             unsigned acked, unsigned failed, int64_t now)
{
    link->tx_acked += acked;
    link->tx_failed += failed;
    link->tx_retries += retries * (acked + failed);
    if (acked) {
        link->tx = sample(rate, wide, now);
    }
}
