// SPDX-License-Identifier: MIT
#include "tx_dma.h"
#include "rx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static wmac_t r;
#define REG(n) WMAC_REG(&r, n)
static const uint8_t sta[] = {2, 3, 0, 0, 0, 1};
static const uint8_t ap[] = {2, 4, 0, 0, 0, 2};
static const uint8_t peer[] = {2, 5, 0, 0, 0, 3};
static const uint8_t tk[16] = {1, 2, 3, 4};
static unsigned mask;

static void receive(rx_phy_t phy, const uint8_t *p, size_t len, size_t stripped)
{
    assert(p && len == 32 && !stripped);
    mask = phy.interfaces;
}

static void filters(void)
{
    wmac_filter(&r, sta, peer);
    wmac_ap_filter(&r, ap);
    assert(REG(0) == 0x502 && REG(8) == 0x402);
    assert(REG(0x40) == 0x302 && REG(0x48) == 0x402);
    for (unsigned offset = 0; offset < 0x80; offset += 0x40) {
        assert(REG(offset + 0x24) == 0x1ffff && REG(offset + 0x2c) == 0x1ffff);
    }
    wmac_filter(&r, sta, NULL);
    assert((REG(0xd8) & 0x110) == 0x110 && !(REG(0xdc) & 0x110));
    assert(REG(0x2c) == 0x1ffff && REG(0x6c) == 0x1ffff);
    wmac_ap_filter(&r, NULL);
    assert(REG(0x24) == 0x1ffff && REG(0x64) == 0x1ffff);
    assert(REG(0x2c) == 0xffff && REG(0x6c) == 0xffff);
    uint8_t bytes[RX_PREFIX + 32] = {[RX_PREFIX] = 32};
    for (unsigned m = 0; m < 16; ++m) {
        mask = 0;
        bytes[3] = m << 4;
        assert(rx_unpack(bytes, sizeof(bytes), receive) == !!(m & 3));
        assert(mask == (m & 3));
    }
    puts("PASS  AP/STA independent address filters, RX matches and station scanning");
}

static void keys(void)
{
    wmac_clear_keys(&r);
    wmac_clear_ap_keys(&r, WMAC_AP_INTERFACE);
    assert(!REG(0x814));
    assert(!wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 0, ap, tk) &&
           !wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 3, ap, tk));
    assert(!wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 8, peer, tk));
    for (unsigned i = 1; i < WMAC_AP_SLOTS; ++i) {
        if (i != 3) {
            assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, i, i < 4 ? ap : peer, tk));
            assert(wmac_ap_index(WMAC_AP_INTERFACE, i) == i + 1);
        }
    }
    assert(REG(0x804) == 0x30103 && REG(0x800) == 0x30000);
    assert(REG(0x814) == 0x1ec && (REG(0x1404 + 2 * 40) >> 16) == 0x41cc);
    uint8_t bank = 0;
    assert(wmac_set_key(&r, 4, peer, WMAC_CCMP, tk, &bank));
    assert(wmac_has_pairwise_key(&r));
    for (unsigned last = 0; last < 4; ++last) {
        for (unsigned next = 0; next < 4; ++next) {
            assert(wmac_set_key(&r, last, peer, WMAC_CCMP, tk, &bank));
            unsigned old = bank ^ 1;
            assert(wmac_set_key(&r, next, peer, WMAC_CCMP, tk, &bank));
            assert(REG(0x1404 + old * 40) >> 30 == last);
            assert(REG(0x1404 + (bank ^ 1) * 40) >> 30 == next);
            assert((REG(0x814) & 0x1fc) == 0x1fc);
        }
    }
    wmac_clear_keys(&r);
    assert(REG(0x814) == 0x1ec && !REG(0x1408 + 40 * 4));
    assert(REG(0x1408 + 40 * 5) == 0x04030201 && REG(0x804) == 0x30103);
    assert(wmac_set_key(&r, 4, peer, WMAC_CCMP, tk, &bank));
    wmac_clear_ap_keys(&r, WMAC_AP_INTERFACE);
    assert(REG(0x814) == 0x10 && REG(0x800) == 0x30103 && REG(0x804) == 0x30000);
    assert(!REG(0x1408 + 40 * 5) && REG(0x1408 + 40 * 4) == 0x04030201);
    puts("PASS  AP/STA key ownership across all group ID rotations and role resets");

    wmac_enable_pmf(&r, WMAC_AP_INTERFACE);
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 4, peer, tk) &&
           wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 1, ap, tk));
    assert(REG(0x804) == 0x10103 && REG(0x800) == 0x30103);
    assert(REG(0x1404 + 5 * 40) >> 16 == 0x16c && REG(0x1404 + 2 * 40) >> 16 == 0x41cc);
    wmac_clear_keys(&r);
    wmac_enable_pmf(&r, 0);
    assert(wmac_set_key(&r, 4, peer, WMAC_CCMP, tk, &bank));
    assert(wmac_set_key(&r, 1, peer, WMAC_CCMP, tk, &bank));
    assert(REG(0x800) == 0x10103 && REG(0x1404 + 4 * 40) >> 16 == 0x6c);
    assert(wmac_set_now_key(&r, 0, 0, peer, tk) && wmac_now_key_matches(&r, 0, 0, peer));
    assert(REG(0x800) == 0x10103);
    wmac_remove_now_key(&r, 0);
    wmac_clear_keys(&r);
    wmac_clear_ap_keys(&r, WMAC_AP_INTERFACE);
    assert(REG(0x800) == 0x30000 && REG(0x804) == 0x30000);
    assert(wmac_set_key(&r, 4, peer, WMAC_CCMP, tk, &bank));
    puts("PASS  PMF receive policy survives group and peer updates independently on both interfaces");
}

static void queues(void)
{
    tx_dma_t a = {0}, b = {0};
    _Alignas(4) uint8_t p[100] = {8, 0x42, [4] = 2, [27] = 0x20};
    _Alignas(4) uint8_t q[100] = {8, 0x41, [4] = 2, [27] = 0x20};
    tx_frame_t one = {p, 64, 9}, two = {q, 64, 11};
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 4, peer, tk));
    assert(tx_dma_start(&r, &a, TXQ_DATA, &two, &(ht_link_t){0}, 0, 0));
    assert(tx_dma_ap(&r, &b, &one, WMAC_AP_INTERFACE, 4, false, 0, 0));
    assert(REG(0x11e0) == (64 | (11u << 12) | (4u << 17)));
    assert(REG(0x121c) == (64 | (9u << 12) | (5u << 17) | (1u << 23)));
    assert(!REG(0xd20) && REG(0xd18) && REG(0xd10));
    REG(0xcc8) = 6;
    REG(0xcc0) = 2;
    tx_events_t sta_events = tx_dma_events(&r), ap_events = tx_dma_ap_events(&r);
    assert(sta_events.done == 4 && !sta_events.errors);
    assert(ap_events.done == 2 && ap_events.errors == 2);
    tx_completion_t c;
    assert(tx_dma_finish(&r, &b, TXQ_AP, ap_events, &c) && c.collision);
    assert(REG(0xcc4) == 2 && a.busy[TXQ_DATA]);
    assert(tx_dma_finish(&r, &a, TXQ_DATA, sta_events, &c) && !c.collision);
    assert(REG(0xcc4) == 4);
    p[0] = 0x80;
    p[1] = 0;
    memset(p + 4, 255, 6);
    assert(tx_dma_ap(&r, &b, &one, WMAC_AP_INTERFACE, 0, false, 0, 0));
    assert(REG(0x121c) == (64 | (9u << 12)));
    assert(tx_dma_start(&r, &a, TXQ_CTRL, &two, &(ht_link_t){0}, 0, 0));
    assert(REG(0x1258) == (64 | (11u << 12) | (4u << 17)));
    for (unsigned slot = 1; slot < WMAC_AP_SLOTS; ++slot) {
        if (slot == 3) {
            continue;
        }
        bool group = slot < 4;
        p[0] = 8;
        p[1] = 0x42;
        p[4] = group ? 255 : 2;
        p[27] = 0x20 | (group ? slot << 6 : 0);
        assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, slot, group ? ap : peer, tk));
        assert(tx_dma_finish(&r, &b, TXQ_AP, ap_events, &c));
        assert(tx_dma_ap(&r, &b, &one, WMAC_AP_INTERFACE, slot, false, 0, 0));
        assert(((REG(0x121c) >> 17) & 0xff) == (0x40 | (slot + 1)));
    }
    puts("PASS  AP/STA separate TX slots, hardware key selection and completion ownership");
}

static void ap_aggregate(void)
{
    _Alignas(4) uint8_t storage[2][128] = {0};
    tx_dma_t tx = {0};
    mac_desc_t tail;
    tx_frame_t members[2];
    ht_link_t link = {.mcs = 0xff};
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *p = storage[i] + TX_DELIMITER;
        p[0] = 0x88;
        p[1] = 0x42;
        memcpy(p + 4, peer, 6);
        memcpy(p + 10, ap, 6);
        p[22] = i ? 0 : 0xf0;
        p[23] = i ? 0 : 0xff;
        p[24] = 5;
        p[29] = 0x20;
        members[i] = (tx_frame_t){p, 64, 19};
    }
    uint8_t *second = members[1].payload;
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 4, peer, tk));
    uint32_t sta_command = REG(0xd10);
    for (unsigned i = 0; i < 4; ++i) {
        unsigned field = (unsigned[]){5, 22, 24, 29}[i];
        second[field] ^= field == 29 ? 0x40 : 1;
        assert(!tx_dma_ap_aggregate(&r, &tx, &tail, members, 2, &link, WMAC_AP_INTERFACE, 4, 0));
        assert(!tx.busy[TXQ_AP]);
        second[field] ^= field == 29 ? 0x40 : 1;
    }
    assert(!tx_dma_ap_aggregate(&r, &tx, &tail, members, 2, &link, WMAC_AP_INTERFACE, 1, 0));
    assert(tx_dma_ap_aggregate(&r, &tx, &tail, members, 2, &link, WMAC_AP_INTERFACE, 4, 0));
    assert(tx.busy[TXQ_AP] && !tx.busy[TXQ_DATA] && tx.head[TXQ_AP].next == &tail);
    assert(tx.head[TXQ_AP].buffer == storage[0] && tail.buffer == storage[1]);
    assert(REG(0x121c) == (136 | (19u << 12) | (5u << 17) | (1u << 23) | (1u << 25)));
    assert(REG(0x1224) == 0x0f008803 && REG(0x122c) == tx_ht_duration(19, true));
    assert(REG(0xd10) == sta_command && REG(0xd18) >> 20 == 0xc22);
    assert(!tx.seq.qos[5] && members[0].payload[23] == 0xff && !second[22]);
    assert(!tx_dma_ap_aggregate(&r, &tx, &tail, members, 2, &link, WMAC_AP_INTERFACE, 4, 0));
    REG(0xcc8) = 2;
    REG(0xcc0) = 0;
    REG(0x1248) = 0x5fff;
    REG(0x123c) = 3;
    tx_completion_t done;
    assert(tx_dma_finish(&r, &tx, TXQ_AP, tx_dma_ap_events(&r), &done));
    assert(done.ba_info == 0x5fff && done.ba_low == 3);
    puts("PASS  SoftAP A-MPDU DMA keeps client, key, TID, sequence wrap and completion on the AP slot");
}

int main(void)
{
    wmac_configure(&r);
    filters();
    keys();
    queues();
    ap_aggregate();
}
