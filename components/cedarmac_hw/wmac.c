// SPDX-License-Identifier: MIT
#include "wmac.h"

enum {
    BSSID = 0, RECEIVER = 0x040, RX_POLICY = 0x0d8, RX_OPTIONS = 0x0f8,
    BA_BASE = 0x250, BA_STRIDE = 0x20, BA_PEER_HI = 4, BA_PEER_LO = 8,
    BA_WINDOW = 12, BA_LOW = 16, BA_HIGH = 20,
    ACK_RATES = 0x400, KEY_POLICY = 0x800,
    TSF_LOAD = 0x2010, TSF0_CONTROL = 0x2020, TSF0_LOW = 0x2024, TSF0_HIGH = 0x2028,
    TSF_CONTROL = 0x205c, TSF_LOW = 0x2060, TSF_HIGH = 0x2064,
    FILTER_ENABLE = 1u << 16, SCAN_BITS = 0x110,
};

static uint32_t mac_lo(const uint8_t *a)
{
    return a[0] | (a[1] << 8) | (a[2] << 16) | ((uint32_t)a[3] << 24);
}

static uint32_t mac_hi(const uint8_t *a)
{
    return a[4] | (a[5] << 8);
}

static void set_address(wmac_t *r, unsigned bank, const uint8_t *a)
{
    WMAC_REG(r, bank) = mac_lo(a);
    WMAC_REG(r, bank + 4) = mac_hi(a);
    WMAC_REG(r, bank + 0x20) = UINT32_MAX;
    WMAC_REG(r, bank + 0x24) |= 0xffff;
}

static void filter(wmac_t *r, unsigned iface, const uint8_t *local, const uint8_t *peer)
{
    // Disable auto-ACK until both halves of both addresses are coherent.
    unsigned rx = RECEIVER + 8 * iface, bssid = BSSID + 8 * iface;
    unsigned policy = RX_POLICY + 4 * iface;
    WMAC_REG(r, rx + 0x24) &= ~FILTER_ENABLE;
    WMAC_REG(r, bssid + 0x24) &= ~FILTER_ENABLE;
    if (!local) {
        return;
    }
    set_address(r, rx, local);
    set_address(r, bssid, peer ? peer : local);
    WMAC_REG(r, policy) = (WMAC_REG(r, policy) & ~SCAN_BITS) | (peer ? 0 : SCAN_BITS);
    WMAC_REG(r, bssid + 0x24) |= FILTER_ENABLE;
    WMAC_REG(r, rx + 0x24) |= FILTER_ENABLE;
}

void wmac_filter(wmac_t *r, const uint8_t station[6], const uint8_t *peer)
{
    filter(r, 0, station, peer);
}

void wmac_ap_filter(wmac_t *r, const uint8_t *ap)
{
    filter(r, 1, ap, ap);
}

void wmac_monitor(wmac_t *r, bool enabled, uint32_t control_types)
{
    // Keep both associations' receive and auto-ACK filters untouched.
    // ESP-IDF uses the fourth receive bank for its passive listener.
    WMAC_REG(r, RX_OPTIONS + 12) = enabled ? control_types & 0xff800000u : 0;
    WMAC_REG(r, RX_POLICY + 12) = enabled ? 0xf0e0 : 0x700f;
}

static bool block_ack(wmac_t *r, unsigned iface, unsigned slot, const uint8_t *peer,
                      uint8_t tid, uint16_t start)
{
    if (iface > 1 || (peer && (tid > 15 || start > 4095))) {
        return false;
    }
    // ESP-IDF v6.1.1 uses 0x250 and 0x230 for the station and
    // 0x210, 0x1f0 and 0x1d0 for AP clients. Keep the roles disjoint.
    unsigned base = BA_BASE - slot * BA_STRIDE;
    // Invalidate before reusing the bitmap for a new sequence space.
    WMAC_REG(r, base) &= ~(1u << 31);
    WMAC_REG(r, base + BA_LOW) = 0;
    WMAC_REG(r, base + BA_HIGH) = 0;
    if (peer) {
        WMAC_REG(r, base + BA_PEER_LO) = mac_lo(peer);
        // Match the receiver filter bank. A wrong bank delivers the
        // data but the radio never sends the corresponding Block ACK.
        WMAC_REG(r, base + BA_PEER_HI) = mac_hi(peer) | (iface << 16);
        // The on-chip responder uses a 64-bit bitmap, independently of
        // the number of frames buffered by our software reorder window.
        WMAC_REG(r, base + BA_WINDOW) = (64u << 13) | start;
        WMAC_REG(r, base) = 0xc0000005u | (tid << 12);
    } else {
        WMAC_REG(r, base) |= 1u << 31;
        WMAC_REG(r, base) = 0;
    }
    return true;
}

bool wmac_block_ack(wmac_t *r, unsigned slot, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    return slot < WMAC_STA_BA_SLOTS && block_ack(r, 0, slot, peer, tid, start);
}

bool wmac_ap_block_ack(wmac_t *r, unsigned iface, unsigned slot, const uint8_t *peer,
                       uint8_t tid, uint16_t start)
{
    return slot < WMAC_AP_BA_SLOTS &&
           block_ack(r, iface, WMAC_STA_BA_SLOTS + slot, peer, tid, start);
}

// The caller has already reset the Wi-Fi peripheral and stopped RX.
// See docs/radio.md for the reset and startup snapshots used here.
static void prepare_dma(wmac_t *r)
{
    // ESP32 soc/soc.h names these boundaries SOC_DMA_LOW and
    // SOC_DIRAM_IRAM_LOW. The MAC has two identical pairs of limits.
    const uint32_t lower = 0x3ffae000u, upper = 0x400a0000u;
    WMAC_REG(r, WMAC_RX_BASE) = 0;
    for (unsigned limit = 0x118; limit <= 0x120; limit += 8) {
        WMAC_REG(r, limit + 4) = lower;
        WMAC_REG(r, limit) = upper;
    }
    WMAC_REG(r, 0x148) |= 0x900;
    WMAC_REG(r, 0x14c) = 0x3000;
    WMAC_REG(r, 0x164) = 12;
}

static void prepare_receiver(wmac_t *r)
{
    // Start with no active address matches, including on interface 1.
    for (unsigned n = 0; n < 2; ++n) {
        WMAC_REG(r, RECEIVER + 0x24 + 8 * n) &= ~FILTER_ENABLE;
        WMAC_REG(r, BSSID + 0x24 + 8 * n) &= ~FILTER_ENABLE;
    }
    WMAC_REG(r, 0x080) &= ~0x200000ffu;
    WMAC_REG(r, 0x09c) = (WMAC_REG(r, 0x09c) & ~(0xffu | (1u << 23))) | 0x08000002u;
    // Keep CedarMAC's receive setting (20 in bits 20..27).
    WMAC_REG(r, 0x114) = (WMAC_REG(r, 0x114) & ~(0xffu << 20)) | (1u << 31) | (20u << 20);

    const uint32_t bar = 1u << 24, ps_poll = 1u << 26;
    for (unsigned n = 0; n < 4; ++n) {
        unsigned policy = RX_POLICY + 4 * n;
        unsigned control = RX_OPTIONS + 4 * n;
        uint32_t keep = ~(0x920u | (n < 2 ? SCAN_BITS : 0));
        WMAC_REG(r, policy) = (WMAC_REG(r, policy) & keep) | 0x45;
        WMAC_REG(r, control) = (WMAC_REG(r, control) & 0xffff) | (n < 2 ? bar | ps_poll : 0);
    }
}

static void prepare_timing(wmac_t *r)
{
    // Apply the changes observed between peripheral reset and station
    // startup. Leave the reset timers and unrelated fields alone.
    WMAC_REG(r, 0xc54) = (WMAC_REG(r, 0xc54) & 0xffff0000u) | 0x0404;
    WMAC_REG(r, 0xc5c) |= 0xffff0000u;
    WMAC_REG(r, 0xc6c) |= 0x00802100u;
    WMAC_REG(r, 0xc78) |= 3;
    WMAC_REG(r, 0xcac) = (WMAC_REG(r, 0xcac) & ~0xf0u) | 0x40;
    WMAC_REG(r, 0xd78) &= ~0xf0u;
}

// The response table is addressed by the receiver's selector. Its
// ordering differs from that of the PHY codes used for transmission.
static unsigned response_code(unsigned selector)
{
    enum { DSSS_1M = 0, OFDM_6M = 11, OFDM_24M = 9 };
    if (selector < 8) {
        return DSSS_1M;
    }
    if (selector < 16) {
        // The short and long preamble groups share the 1 Mbps code.
        unsigned rate = selector & 3;
        return selector < 12 && rate ? 4 + rate : rate;
    }
    bool fast = (selector >= 24 && selector <= 27) || selector == 31;
    return fast ? OFDM_24M : OFDM_6M;
}

static void prepare_responses(wmac_t *r)
{
    for (unsigned first = 0; first < 32; first += 4) {
        uint32_t rates = 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            rates |= response_code(first + byte) << (byte * 8);
        }
        WMAC_REG(r, ACK_RATES + first) = rates;
    }
}

static void start_tsf(wmac_t *r)
{
    const uint32_t run = 0xc2000000u;
    WMAC_REG(r, TSF_CONTROL) &= ~run;
    WMAC_REG(r, TSF_LOW) = 0;
    WMAC_REG(r, TSF_HIGH) = 0;
    WMAC_REG(r, TSF_LOAD) |= 1u << 7;
    WMAC_REG(r, TSF_CONTROL) |= run;
}

void wmac_pair_tsf(wmac_t *r, uint32_t half_period_us)
{
    // Hardware inserts timestamps at transmission. Bank 1 is the main
    // AP. Bank 0 must be running before loading its nonzero offset,
    // otherwise enabling the counter starts it at zero.
    start_tsf(r);
    WMAC_REG(r, TSF0_CONTROL) |= 1u << 31;
    WMAC_REG(r, TSF0_LOW) = half_period_us;
    WMAC_REG(r, TSF0_HIGH) = 0;
    WMAC_REG(r, TSF_LOAD) |= 1u << 6;
}

void wmac_csi(wmac_t *r, bool enabled, bool ack)
{
    const uint32_t estimates = 1u << 23, ack_type = 1u << 29;
    for (unsigned i = 0; i < 2; ++i) {
        unsigned reg = RX_OPTIONS + 4 * i;
        WMAC_REG(r, reg) = (WMAC_REG(r, reg) & ~ack_type) | (enabled && ack ? ack_type : 0);
    }
    WMAC_REG(r, 0x09c) = (WMAC_REG(r, 0x09c) & ~estimates) | (enabled ? estimates : 0);
}

void wmac_configure(wmac_t *r)
{
    WMAC_REG(r, WMAC_IRQ_ENABLE) = 0;
    WMAC_REG(r, WMAC_IRQ_CLEAR) = UINT32_MAX;
    prepare_dma(r);
    prepare_receiver(r);
    prepare_timing(r);
    prepare_responses(r);

    // wmac_clear_keys also initializes the interface zero policy.
    wmac_clear_keys(r);
    WMAC_REG(r, KEY_POLICY + 4) = 0x30000;
    WMAC_REG(r, KEY_POLICY + 8) = 0;
    WMAC_REG(r, KEY_POLICY + 12) = 0;
    WMAC_REG(r, KEY_POLICY + 16) = 0;
    start_tsf(r);
}
