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
    assert(wmac_ap_index(WMAC_AP_INTERFACE, slot) == index);
    assert(wmac_set_ap_key(&mac, WMAC_AP_INTERFACE, slot, addr, key));
    assert(wmac_ap_key_enabled(&mac, WMAC_AP_INTERFACE, slot));
    unsigned info = REG(0x1404 + 40 * index);
    assert(((info >> 21) & 7) == 2 && (info >> 30) == 0);
    _Alignas(4) uint8_t bytes[96] = {8, 0x42, [4] = 2, [27] = 0x20};
    tx_frame_t f = {bytes, 64, 0};
    tx_dma_t tx = {0};
    assert(tx_dma_ap(&mac, &tx, &f, WMAC_AP_INTERFACE, slot, false, 0, 0));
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

// IF0 borrows the idle station key, then the tail of the AP pool.
// Exercise both directions of teardown with identical AIDs and GTK IDs.
static void virtual_aps(void)
{
    for (unsigned now = 0; now <= sizeof(pool); ++now) {
        assert(wmac_partition_keys(now));
        unsigned total = wmac_ap_capacity() + 1;
        assert(!wmac_partition_aps(total + 1));
        assert(wmac_ap_index(0, 1) == UINT32_MAX);
        for (unsigned second = 1; second <= total && second <= WMAC_AP_CLIENTS; ++second) {
            assert(wmac_partition_aps(second) && !wmac_partition_keys(0));
            assert(wmac_bss_capacity(0) == second && wmac_bss_capacity(1) == total - second);
            assert(!wmac_bss_capacity(2) && wmac_ap_index(2, 1) == UINT32_MAX);
            uint32_t masks[2] = {0};
            for (unsigned iface = 0; iface < 2; ++iface) {
                unsigned end = WMAC_PAIRWISE_SLOT + wmac_bss_capacity(iface);
                for (unsigned slot = 0; slot < WMAC_AP_SLOTS; ++slot) {
                    bool group = slot < WMAC_PAIRWISE_SLOT;
                    unsigned index = wmac_ap_index(iface, slot);
                    if (slot == 0 || slot == 3 || slot >= end) {
                        assert(index == UINT32_MAX && !wmac_set_ap_key(&mac, iface, slot, addr, key));
                        continue;
                    }
                    if (group) {
                        assert(index == 2 * iface + slot - 1);
                    } else {
                        unsigned pos = slot - WMAC_PAIRWISE_SLOT;
                        assert(index == (iface ? pool[pos] :
                                         pos ? pool[total - second + pos - 1] : 4));
                    }
                    assert(!(REG(0x814) & (1u << index)));
                    assert(wmac_set_ap_key(&mac, iface, slot, addr, key));
                    masks[iface] |= 1u << index;
                    unsigned info = REG(0x1404 + 40 * index);
                    assert(((info >> 24) & 1) == iface && (info >> 30) == (group ? slot : 0));
                    _Alignas(4) uint8_t bytes[64] = {8, 0x42, [4] = group ? 0xff : 2,
                                                     [27] = 0x20 | (group ? slot << 6 : 0)};
                    tx_frame_t frame = {bytes, sizeof(bytes), 0};
                    tx_dma_t tx = {0};
                    assert(tx_dma_ap(&mac, &tx, &frame, iface, slot, false, 0, 0));
                    assert((REG(0x121c) >> 17 & 0xff) == (iface << 6 | index));
                }
            }
            assert(!(masks[0] & masks[1]) && REG(0x814) == (masks[0] | masks[1]));
            for (unsigned i = 0; i < now; ++i) {
                assert(!(REG(0x814) & (1u << wmac_now_index(i))));
            }
            unsigned retained = second % 2;
            wmac_enable_pmf(&mac, retained);
            wmac_clear_ap_keys(&mac, !retained);
            assert(wmac_software_mgmt(&mac, retained) && REG(0x814) == masks[retained]);
            wmac_clear_ap_keys(&mac, retained);
            assert(!REG(0x814) && wmac_partition_aps(0));
        }
    }
    puts("PASS  Dual SoftAP key allocation, GTK and PTK selectors, independent cleanup at every split");
}

static void virtual_sequences(void)
{
    assert(wmac_partition_aps(1));
    tx_dma_t tx = {.seq.legacy = 17, .virtual_legacy = 4095};
    _Alignas(4) uint8_t bytes[64] = {0x80, [4] = 0xff};
    tx_frame_t frame = {bytes, sizeof(bytes), TX_CCK_1};
    assert(tx_dma_ap(&mac, &tx, &frame, 0, 0, false, 0, 0));
    assert(bytes[22] == 0xf0 && bytes[23] == 0xff && !tx.virtual_legacy && tx.seq.legacy == 17);
    tx.busy[TXQ_AP] = false;
    assert(tx_dma_ap(&mac, &tx, &frame, 0, 0, false, 1, 0));
    assert(bytes[1] & 8);
    assert(bytes[22] == 0xf0 && bytes[23] == 0xff && !tx.virtual_legacy && tx.seq.legacy == 17);
    tx.busy[TXQ_AP] = false;
    assert(tx_dma_ap(&mac, &tx, &frame, 1, 0, false, 0, 0));
    assert(!(bytes[1] & 8) && bytes[22] == 0x10 && bytes[23] == 1);
    assert(!tx.virtual_legacy && tx.seq.legacy == 18);
    tx.busy[TXQ_AP] = false;
    assert(tx_dma_ap(&mac, &tx, &frame, 0, 0, false, 0, 0));
    assert(!bytes[22] && !bytes[23] && tx.virtual_legacy == 1 && tx.seq.legacy == 18);
    assert(wmac_partition_aps(0));
    puts("PASS  Two APs keep independent non-QoS sequence numbers through retry and wraparound");
}

int main(void)
{
    assert(wmac_now_capacity() == 6 && wmac_ap_capacity() == 4);
    virtual_sequences();
    for (unsigned now = 0; now <= sizeof(pool); ++now) {
        assert(wmac_partition_keys(now) && !wmac_partition_keys(11));
        unsigned ap = sizeof(pool) - now;
        assert(wmac_now_capacity() == now && wmac_ap_capacity() == ap);
        uint8_t bank = 0;
        assert(wmac_set_key(&mac, 1, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_key(&mac, 2, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_key(&mac, 4, addr, WMAC_CCMP, key, &bank));
        assert(wmac_set_ap_key(&mac, WMAC_AP_INTERFACE, 1, addr, key) &&
               wmac_set_ap_key(&mac, WMAC_AP_INTERFACE, 2, addr, key));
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
        assert(wmac_now_index(now) == UINT32_MAX &&
               wmac_ap_index(WMAC_AP_INTERFACE, 4 + ap) == UINT32_MAX);
        assert(!wmac_set_now_key(&mac, 0, now, addr, key) && !wmac_now_key_matches(&mac, 0, now, addr));
        assert(!wmac_set_ap_key(&mac, WMAC_AP_INTERFACE, 4 + ap, addr, key) &&
               !wmac_ap_key_enabled(&mac, WMAC_AP_INTERFACE, 4 + ap));
        wmac_remove_now_key(&mac, now);
        wmac_remove_ap_key(&mac, WMAC_AP_INTERFACE, 4 + ap);
        assert(!(ap_mask & now_mask) && REG(0x814) == (31 | ap_mask | now_mask));
        for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
            wmac_remove_now_key(&mac, i);
        }
        assert(REG(0x814) == (31 | ap_mask));
        for (unsigned i = 0; i < now; ++i) {
            assert(wmac_set_now_key(&mac, 0, i, addr, key));
        }
        wmac_clear_ap_keys(&mac, WMAC_AP_INTERFACE);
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
    virtual_aps();
    puts("PASS  All eleven AP and ESP-NOW splits, TX selectors and independent key cleanup");
}
