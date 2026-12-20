// SPDX-License-Identifier: MIT
// Check key ownership and the selectors used by both transmit queues.
#include "tx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static wmac_t mac;
#define REG(offset) WMAC_REG(&mac, offset)
static const uint8_t key[16] = {1, 2, 3, 4}, addr[6] = {2, 3, 5, 7, 11, 13};
static const uint8_t pool[] = {5, 6, 7, 8, 19, 20, 21, 22, 23, 24};

static void access_point(unsigned slot, unsigned index)
{
    assert(wmac_ap_index(slot) == index);
    assert(wmac_set_ap_key(&mac, slot, addr, key));
    assert(wmac_ap_key_enabled(&mac, slot));
    unsigned info = REG(0x1404 + 40 * index);
    assert(((info >> 21) & 7) == 2 && (info >> 30) == 0);
    _Alignas(4) uint8_t bytes[96] = {8, 0x42, [4] = 2, [27] = 0x20};
    tx_frame_t f = {bytes, 64, 0};
    tx_dma_t tx = {0};
    assert(tx_dma_ap(&mac, &tx, &f, slot, false, 0, 0));
    assert((REG(0x121c) >> 17 & 0xff) == (0x40 | index));
}

static void connectionless(unsigned slot, unsigned index)
{
    unsigned iface = slot % 2;
    assert(wmac_now_index(slot) == index);
    assert(wmac_set_now_key(&mac, iface, slot, addr, key));
    assert(wmac_now_key_matches(&mac, iface, slot, addr));
    assert(!wmac_now_key_matches(&mac, 1 - iface, slot, addr));
    unsigned info = REG(0x1404 + 40 * index);
    assert(((info >> 21) & 7) == 3 && (info >> 30) == 3);
    _Alignas(4) uint8_t bytes[96] = {0xd0, 0x40, [27] = 0xe0, [32] = 0x7f, 0x18, 0xfe, 0x34};
    memcpy(bytes + 4, addr, 6);
    tx_frame_t f = {bytes, 64, 0};
    tx_dma_t tx = {0};
    assert(tx_dma_now(&mac, &tx, &f, iface, slot, 0, 0));
    assert((REG(0x11a4) >> 17 & 0xff) == (iface << 6 | index));
}

int main(void)
{
    assert(wmac_now_capacity() == 6 && wmac_ap_capacity() == 4);
    for (unsigned now = 0; now <= sizeof(pool); ++now) {
        assert(wmac_partition_keys(now) && !wmac_partition_keys(11));
        unsigned ap = sizeof(pool) - now;
        assert(wmac_now_capacity() == now && wmac_ap_capacity() == ap);
        uint8_t bank = 0;
        assert(wmac_set_key(&mac, 1, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_key(&mac, 2, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_key(&mac, 4, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_ap_key(&mac, 1, addr, key) && wmac_set_ap_key(&mac, 2, addr, key));
        assert(REG(0x814) == 31);
        uint32_t ap_mask = 0, now_mask = 0;
        for (unsigned i = 0; i < ap; ++i) {
            access_point(4 + i, pool[i]);
            ap_mask |= 1u << pool[i];
        }
        for (unsigned i = 0; i < now; ++i) {
            unsigned index = pool[sizeof(pool) - 1 - i];
            connectionless(i, index);
            now_mask |= 1u << index;
        }
        assert(wmac_now_index(now) == UINT32_MAX && wmac_ap_index(4 + ap) == UINT32_MAX);
        assert(!wmac_set_now_key(&mac, 0, now, addr, key) && !wmac_now_key_matches(&mac, 0, now, addr));
        assert(!wmac_set_ap_key(&mac, 4 + ap, addr, key) && !wmac_ap_key_enabled(&mac, 4 + ap));
        wmac_remove_now_key(&mac, now);
        wmac_remove_ap_key(&mac, 4 + ap);
        assert(!(ap_mask & now_mask) && REG(0x814) == (31 | ap_mask | now_mask));
        for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
            wmac_remove_now_key(&mac, i);
        }
        assert(REG(0x814) == (31 | ap_mask));
        for (unsigned i = 0; i < now; ++i) {
            assert(wmac_set_now_key(&mac, 0, i, addr, key));
        }
        wmac_clear_ap_keys(&mac);
        assert(REG(0x814) == (19 | now_mask));
        wmac_clear_keys(&mac);
        assert(REG(0x814) == now_mask);
        for (unsigned i = 0; i < now; ++i) {
            assert(wmac_now_key_matches(&mac, 0, i, addr));
            wmac_remove_now_key(&mac, i);
        }
        assert(!REG(0x814));
        for (unsigned i = 0; i < sizeof(pool); ++i) {
            for (unsigned word = 0; word < 40; word += 4) {
                assert(!REG(0x1400 + pool[i] * 40 + word));
            }
        }
    }
    puts("PASS  All eleven AP and ESP-NOW splits, TX selectors and independent key cleanup");
}
