// SPDX-License-Identifier: MIT
#include "wmac.h"

enum {
    BSSID = 0, RECEIVER = 0x040, RX_POLICY = 0x0d8, RX_OPTIONS = 0x0f8,
    BA_CONTROL = 0x250, BA_PEER_HI = 0x254, BA_PEER_LO = 0x258,
    BA_WINDOW = 0x25c, BA_LOW = 0x260, BA_HIGH = 0x264,
    ACK_RATES = 0x400, KEY_POLICY = 0x800,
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

void wmac_filter(wmac_t *r, const uint8_t station[6], const uint8_t *peer)
{
    // Disable auto-ACK until both halves of both addresses are coherent.
    WMAC_REG(r, RECEIVER + 0x24) &= ~FILTER_ENABLE;
    WMAC_REG(r, BSSID + 0x24) &= ~FILTER_ENABLE;
    set_address(r, RECEIVER, station);
    set_address(r, BSSID, peer ? peer : station);
    uint32_t policy = WMAC_REG(r, RX_POLICY) & ~SCAN_BITS;
    WMAC_REG(r, RX_POLICY) = peer ? policy : policy | SCAN_BITS;
    WMAC_REG(r, BSSID + 0x24) |= FILTER_ENABLE;
    WMAC_REG(r, RECEIVER + 0x24) |= FILTER_ENABLE;
}

bool wmac_block_ack(wmac_t *r, const uint8_t *peer, uint8_t tid, uint16_t start)
{
    if (peer && (tid > 15 || start > 4095)) {
        return false;
    }
    // Invalidate before reusing the bitmap for a new sequence space.
    WMAC_REG(r, BA_CONTROL) &= ~(1u << 31);
    WMAC_REG(r, BA_LOW) = 0;
    WMAC_REG(r, BA_HIGH) = 0;
    if (peer) {
        WMAC_REG(r, BA_PEER_LO) = mac_lo(peer);
        WMAC_REG(r, BA_PEER_HI) = mac_hi(peer);
        // The on-chip responder uses a 64-bit bitmap, independently of
        // the number of frames buffered by our software reorder window.
        WMAC_REG(r, BA_WINDOW) = (64u << 13) | start;
        WMAC_REG(r, BA_CONTROL) = 0xc0000005u | (tid << 12);
    } else {
        WMAC_REG(r, BA_CONTROL) |= 1u << 31;
        WMAC_REG(r, BA_CONTROL) = 0;
    }
    return true;
}

// Each entry describes one read-modify-write. Some reset values are
// silicon-specific. Only the fields listed here belong to the station.
typedef struct {
    uint16_t offset;
    uint32_t clear, set;
} field_t;

static void defaults(wmac_t *r)
{
    static const field_t fields[] = {
        // Contention and interframe timing
        {0xc6c, 0, 0x80802100}, {0xc74, 0, 8}, {0xc78, 0, 3}, {0xd78, 0xf0, 0},
        {0xc54, 0xffff, 0x0404}, {0xc1c, 0xfff, 0xc00000f0},
        {0xc20, 0xfff, 0xf0}, {0xc24, 0xfff, 0xf0}, {0xcac, 0xf0, 0x40},
        {0xc5c, 0, 0xffff0000}, {0xc88, 0x0f000000, 0}, {0x288, 0, 2},
        {0x284, 7, 0x20},
        // Receive vector, DMA, and aggregate handling
        {0x10c, 0xf0, 0}, {0x114, 0x0ff00000, 0x81400000},
        {0x080, 0x200000ff, 0}, {0x148, 0, 0x900}, {0x09c, 0xff, 0x08000002},
    };
    for (unsigned i = 0; i < sizeof(fields) / sizeof(*fields); ++i) {
        const field_t *f = &fields[i];
        uint32_t value = WMAC_REG(r, f->offset);
        WMAC_REG(r, f->offset) = (value & ~f->clear) | f->set;
    }
}

void wmac_configure(wmac_t *r)
{
    WMAC_REG(r, WMAC_IRQ_ENABLE) = 0;
    WMAC_REG(r, WMAC_IRQ_CLEAR) = UINT32_MAX;
    defaults(r);

    // One response rate per incoming PHY code, four codes per word.
    static const uint32_t responses[] = {
        0, 0, 0x07060500, 0x03020100, 0x0b0b0b0b, 0x0b0b0b0b, 0x09090909, 0x090b0b0b,
    };
    for (unsigned i = 0; i < 8; ++i) {
        WMAC_REG(r, ACK_RATES + 4 * i) = responses[i];
        unsigned antenna = 0x125c - 60 * i;
        WMAC_REG(r, antenna) = (WMAC_REG(r, antenna) & ~0x1fu) | 0x20;
    }
    for (unsigned i = 0; i < 5; ++i) {
        WMAC_REG(r, KEY_POLICY + 4 * i) = i < 2 ? 0x30000 : 0;
    }
    wmac_clear_keys(r);

    for (unsigned i = 0; i < 4; ++i) {
        uint32_t policy = WMAC_REG(r, RX_POLICY + 4 * i);
        uint32_t clear = 0x920u | (i < 2 ? SCAN_BITS : 0);
        WMAC_REG(r, RX_POLICY + 4 * i) = (policy & ~clear) | 0x45;
        uint32_t options = WMAC_REG(r, RX_OPTIONS + 4 * i) & 0xffff;
        WMAC_REG(r, RX_OPTIONS + 4 * i) = options | (i < 2 ? 0x05000000 : 0);
    }
    for (unsigned i = 0; i < 2; ++i) {
        WMAC_REG(r, BSSID + 0x24 + 8 * i) &= ~FILTER_ENABLE;
        WMAC_REG(r, RECEIVER + 0x24 + 8 * i) &= ~FILTER_ENABLE;
        // Both DMA regions must include the ESP32 internal RAM.
        WMAC_REG(r, 0x11c + 8 * i) = 0x3ffae000;
        WMAC_REG(r, 0x118 + 8 * i) = 0x400a0000;
    }
    WMAC_REG(r, WMAC_RX_BASE) = 0;
    WMAC_REG(r, 0x14c) = 0x3000;
    WMAC_REG(r, 0x158) = 0;
    WMAC_REG(r, 0x164) = 12;

    // Reset the station timestamp counter while its clock is stopped.
    WMAC_REG(r, TSF_CONTROL) &= ~0xc2000000u;
    WMAC_REG(r, TSF_LOW) = 0;
    WMAC_REG(r, TSF_HIGH) = 0;
    WMAC_REG(r, 0x2010) |= 0x80;
    WMAC_REG(r, TSF_CONTROL) |= 0xc2000000u;
}
