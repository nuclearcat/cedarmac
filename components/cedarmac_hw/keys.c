// SPDX-License-Identifier: MIT
#include "wmac.h"

#include <stdatomic.h>

enum {
    IF0_POLICY = 0x800, ACTIVE = 0x814, TABLE = 0x1400,
    STRIDE = 40, KEY_OFFSET = 8, TEMPORAL_BYTES = 16,
    NOW_LAST = 24,
    DATA_ONLY = 0x10000, ALL_TRAFFIC = 0x30000, KEY_CONTROL = 0x103,
};

#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
_Static_assert(WMAC_AP_INTERFACE == 1, "virtual AP requires the shared Wi-Fi radio");
static unsigned reserved_virtual;

bool wmac_partition_aps(unsigned virtual_clients)
{
    if (virtual_clients > WMAC_AP_CLIENTS || virtual_clients > wmac_ap_capacity() + 1) {
        return false;
    }
    reserved_virtual = virtual_clients;
    return true;
}
#endif

#ifdef CONFIG_CEDARMAC_KEY_SPLIT
_Static_assert(WMAC_AP_INTERFACE == 1, "split requires the shared Wi-Fi radio");
static unsigned reserved_now = WMAC_DEFAULT_NOW;

bool wmac_partition_keys(unsigned now)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (reserved_virtual) {
        return false;
    }
#endif
    if (now > WMAC_SHARED_KEYS) {
        return false;
    }
    reserved_now = now;
    return true;
}

unsigned wmac_now_capacity(void)
{
    return reserved_now;
}
#endif

// Reuse exactly the physical entries already owned by the two roles.
// The AP allocates from the front, ESP-NOW from the back.
static unsigned pairwise(unsigned position)
{
    return position < WMAC_DEFAULT_AP ? WMAC_PAIRWISE_SLOT + 1 + position
                                       : NOW_LAST + 1 - WMAC_SHARED_KEYS + position;
}

static uint32_t word(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool wmac_has_pairwise_key(const wmac_t *r)
{
    return WMAC_REG(r, ACTIVE) & (1u << WMAC_PAIRWISE_SLOT);
}

void wmac_enable_pmf(wmac_t *r, unsigned iface)
{
    if (iface <= WMAC_AP_INTERFACE) {
        unsigned policy = IF0_POLICY + 4 * iface;
        WMAC_REG(r, policy) = (WMAC_REG(r, policy) & ~ALL_TRAFFIC) | DATA_ONLY;
    }
}

bool wmac_software_mgmt(const wmac_t *r, unsigned iface)
{
    return iface <= WMAC_AP_INTERFACE &&
           (WMAC_REG(r, IF0_POLICY + 4 * iface) & ALL_TRAFFIC) == DATA_ONLY;
}

static void clear_entry(wmac_t *r, unsigned index)
{
    WMAC_REG(r, ACTIVE) &= ~(1u << index);
    for (unsigned i = 0; i < STRIDE; i += 4) {
        WMAC_REG(r, TABLE + STRIDE * index + i) = 0;
    }
}

void wmac_clear_keys(wmac_t *r)
{
    WMAC_REG(r, IF0_POLICY) = ALL_TRAFFIC;
    for (unsigned i = 0; i < WMAC_STA_GROUP_SLOTS; ++i) {
        clear_entry(r, i);
    }
    clear_entry(r, WMAC_PAIRWISE_SLOT);
}

static uint32_t key_info(unsigned iface, unsigned index, unsigned id,
                         const uint8_t peer[6], wmac_cipher_t cipher, bool pmf)
{
    // Pairwise key ID 3 identifies ESP-NOW regardless of physical entry.
    unsigned usage = index < WMAC_GROUP_KEYS ? 6u : (id == 3 || pmf ? 3u : 2u);
    return peer[4] | (peer[5] << 8) | ((uint32_t)cipher << 18) |
           (usage << 21) | (iface << 24) | (id << 30);
}

static bool program_key(wmac_t *r, unsigned iface, unsigned index, unsigned id, const uint8_t peer[6],
                        wmac_cipher_t cipher, const uint8_t temporal[16])
{
    if (!peer || !temporal || (cipher != WMAC_TKIP && cipher != WMAC_CCMP)) {
        return false;
    }
    uint32_t mask = 1u << index;
    unsigned base = TABLE + STRIDE * index;
    unsigned policy = IF0_POLICY + 4 * iface;
    bool pmf = wmac_software_mgmt(r, iface);
    WMAC_REG(r, ACTIVE) &= ~mask;
    WMAC_REG(r, base) = word(peer);
    WMAC_REG(r, base + 4) = key_info(iface, index, id, peer, cipher, pmf);

    // Only the 128-bit temporal key goes to hardware, even with TKIP.
    // The Michael keys stay in software. Clear spare words on every rekey.
    for (unsigned i = 0; i < STRIDE - KEY_OFFSET; i += 4) {
        WMAC_REG(r, base + KEY_OFFSET + i) = i < TEMPORAL_BYTES ? word(temporal + i) : 0;
    }
    WMAC_REG(r, policy) = (pmf ? DATA_ONLY : ALL_TRAFFIC) | KEY_CONTROL;
    atomic_thread_fence(memory_order_release);
    WMAC_REG(r, ACTIVE) |= mask;
    return true;
}

bool wmac_set_key(wmac_t *r, unsigned index, const uint8_t peer[6],
                  wmac_cipher_t cipher, const uint8_t temporal[16], uint8_t *next_group)
{
    if (index == WMAC_PAIRWISE_SLOT) {
        return program_key(r, 0, index, 0, peer, cipher, temporal);
    }
    if (index >= WMAC_GROUP_KEYS) {
        return false;
    }
    unsigned slot = index;
    if (WMAC_AP_INTERFACE) {
        if (!next_group || *next_group >= WMAC_STA_GROUP_SLOTS) {
            return false;
        }
        // Keep both generations across a GTK change, including a peer
        // that rotates between IDs of the same parity. Update in place
        // when the AP reuses a key ID.
        slot = *next_group;
        for (unsigned i = 0; i < WMAC_STA_GROUP_SLOTS; ++i) {
            if ((WMAC_REG(r, ACTIVE) & (1u << i)) &&
                WMAC_REG(r, TABLE + STRIDE * i + 4) >> 30 == index) {
                slot = i;
                break;
            }
        }
    }
    if (!program_key(r, 0, slot, index, peer, cipher, temporal)) {
        return false;
    }
    if (WMAC_AP_INTERFACE) {
        *next_group = slot ^ 1;
    }
    return true;
}

unsigned wmac_bss_capacity(unsigned iface)
{
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (!iface) {
        return reserved_virtual;
    }
    if (iface == WMAC_AP_INTERFACE && reserved_virtual) {
        return wmac_ap_capacity() + 1 - reserved_virtual;
    }
#endif
    return iface == WMAC_AP_INTERFACE ? wmac_ap_capacity() : 0;
}

unsigned wmac_ap_index(unsigned iface, unsigned slot)
{
    if (slot >= WMAC_AP_SLOTS || (WMAC_AP_INTERFACE && (slot == 0 || slot == 3))) {
        return UINT32_MAX;
    }
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    if (!iface && reserved_virtual) {
        // IF0 GTK IDs 1/2 occupy 0/1. Its first client inherits the
        // station entry. Other AIDs follow the primary AP's last PTK.
        if (slot < WMAC_GROUP_KEYS) {
            return slot - 1;
        }
        unsigned position = slot - WMAC_GROUP_KEYS;
        if (position >= reserved_virtual) {
            return UINT32_MAX;
        }
        return position ? pairwise(wmac_bss_capacity(WMAC_AP_INTERFACE) + position - 1)
                        : WMAC_PAIRWISE_SLOT;
    }
#endif
    if (iface != WMAC_AP_INTERFACE) {
        return UINT32_MAX;
    }
    if (iface && slot >= WMAC_GROUP_KEYS) {
        unsigned position = slot - WMAC_GROUP_KEYS;
        return position < wmac_bss_capacity(iface) ? pairwise(position) : UINT32_MAX;
    }
    // Shared mode gives physical slots 2/3 to AP group IDs 1/2.
    return slot + iface;
}

bool wmac_set_ap_key(wmac_t *r, unsigned iface, unsigned slot, const uint8_t peer[6], const uint8_t tk[16])
{
    unsigned index = wmac_ap_index(iface, slot);
    unsigned id = slot < WMAC_GROUP_KEYS ? slot : 0;
    return index != UINT32_MAX &&
           program_key(r, iface, index, id, peer, WMAC_CCMP, tk);
}

bool wmac_ap_key_enabled(const wmac_t *r, unsigned iface, unsigned slot)
{
    unsigned index = wmac_ap_index(iface, slot);
    return index != UINT32_MAX && (WMAC_REG(r, ACTIVE) & (1u << index));
}

void wmac_remove_ap_key(wmac_t *r, unsigned iface, unsigned slot)
{
    unsigned index = wmac_ap_index(iface, slot);
    if (index != UINT32_MAX) {
        clear_entry(r, index);
    }
}

void wmac_clear_ap_keys(wmac_t *r, unsigned iface)
{
    if (wmac_ap_index(iface, 1) == UINT32_MAX) {
        return;
    }
    WMAC_REG(r, IF0_POLICY + 4 * iface) = ALL_TRAFFIC;
    for (unsigned slot = 0; slot < WMAC_AP_SLOTS; ++slot) {
        wmac_remove_ap_key(r, iface, slot);
    }
}

unsigned wmac_now_index(unsigned slot)
{
#ifdef CONFIG_CEDARMAC_KEY_SPLIT
    return slot < wmac_now_capacity() ? pairwise(WMAC_SHARED_KEYS - 1 - slot) : UINT32_MAX;
#else
    return slot < WMAC_NOW_KEYS ? NOW_LAST - slot : UINT32_MAX;
#endif
}

bool wmac_set_now_key(wmac_t *r, unsigned iface, unsigned slot,
                      const uint8_t peer[6], const uint8_t lmk[16])
{
    // ESP32 ESP-NOW key entries use key type 3 and selector 3 even
    // though there is only one LMK per unicast peer.
    unsigned index = wmac_now_index(slot);
    return iface <= WMAC_AP_INTERFACE && index != UINT32_MAX && peer && !(peer[0] & 1) &&
           program_key(r, iface, index, 3, peer, WMAC_CCMP, lmk);
}

bool wmac_now_key_matches(const wmac_t *r, unsigned iface, unsigned slot, const uint8_t peer[6])
{
    unsigned index = wmac_now_index(slot);
    if (iface > WMAC_AP_INTERFACE || index == UINT32_MAX || !peer) {
        return false;
    }
    unsigned base = TABLE + STRIDE * index;
    return (WMAC_REG(r, ACTIVE) & (1u << index)) && WMAC_REG(r, base) == word(peer) &&
           WMAC_REG(r, base + 4) == key_info(iface, index, 3, peer, WMAC_CCMP, false);
}

void wmac_remove_now_key(wmac_t *r, unsigned slot)
{
    unsigned index = wmac_now_index(slot);
    if (index != UINT32_MAX) {
        clear_entry(r, index);
    }
}
