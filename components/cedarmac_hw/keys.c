// SPDX-License-Identifier: MIT
#include "wmac.h"

#include <stdatomic.h>

enum {
    IF0_POLICY = 0x800, ACTIVE = 0x814, TABLE = 0x1400,
    STRIDE = 40, KEY_OFFSET = 8, TEMPORAL_BYTES = 16,
    STATION_SLOTS = WMAC_PAIRWISE_SLOT + 1,
};

static uint32_t word(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool wmac_has_pairwise_key(const wmac_t *r)
{
    return WMAC_REG(r, ACTIVE) & (1u << WMAC_PAIRWISE_SLOT);
}

void wmac_clear_keys(wmac_t *r)
{
    // Disable all station slots before overwriting their contents. Other
    // interfaces can use the upper bits of the enable register.
    WMAC_REG(r, ACTIVE) &= ~((1u << STATION_SLOTS) - 1);
    WMAC_REG(r, IF0_POLICY) = 0x30000;
    for (unsigned offset = 0; offset < STATION_SLOTS * STRIDE; offset += 4) {
        WMAC_REG(r, TABLE + offset) = 0;
    }
}

static bool program_key(wmac_t *r, unsigned index, const uint8_t peer[6],
                        wmac_cipher_t cipher, const uint8_t temporal[16])
{
    if (!peer || !temporal || (cipher != WMAC_TKIP && cipher != WMAC_CCMP)) {
        return false;
    }
    // Key ID occupies the top two bits. The pairwise key uses ID 0.
    bool group = index < WMAC_GROUP_KEYS;
    uint32_t usage = group ? 6u : 2u;
    uint32_t id = group ? index : 0;
    uint32_t info = peer[4] | (peer[5] << 8) | ((uint32_t)cipher << 18) |
                    (usage << 21) | (id << 30);
    uint32_t mask = 1u << index;
    unsigned base = TABLE + STRIDE * index;
    WMAC_REG(r, ACTIVE) &= ~mask;
    WMAC_REG(r, base) = word(peer);
    WMAC_REG(r, base + 4) = info;

    // Only the 128-bit temporal key goes to hardware, even with TKIP.
    // The Michael keys stay in software. Clear spare words on every rekey.
    for (unsigned i = 0; i < STRIDE - KEY_OFFSET; i += 4) {
        WMAC_REG(r, base + KEY_OFFSET + i) = i < TEMPORAL_BYTES ? word(temporal + i) : 0;
    }
    WMAC_REG(r, IF0_POLICY) = 0x30103;
    atomic_thread_fence(memory_order_release);
    WMAC_REG(r, ACTIVE) |= mask;
    return true;
}

bool wmac_set_key(wmac_t *r, unsigned index, const uint8_t peer[6],
                  wmac_cipher_t cipher, const uint8_t temporal[16])
{
    return index < STATION_SLOTS && program_key(r, index, peer, cipher, temporal);
}

bool wmac_set_ap_key(wmac_t *r, unsigned slot, const uint8_t peer[6], const uint8_t tk[16])
{
    return slot < WMAC_AP_SLOTS && program_key(r, slot, peer, WMAC_CCMP, tk);
}

bool wmac_ap_key_enabled(const wmac_t *r, unsigned slot)
{
    return slot < WMAC_AP_SLOTS && (WMAC_REG(r, ACTIVE) & (1u << slot));
}

void wmac_remove_ap_key(wmac_t *r, unsigned slot)
{
    if (slot >= WMAC_AP_SLOTS) {
        return;
    }
    WMAC_REG(r, ACTIVE) &= ~(1u << slot);
    for (unsigned i = 0; i < STRIDE; i += 4) {
        WMAC_REG(r, TABLE + STRIDE * slot + i) = 0;
    }
}
