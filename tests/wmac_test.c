// SPDX-License-Identifier: MIT
#include "tx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// Use literal byte offsets here to catch mistakes in driver register names.
static wmac_t r;
#define REG(off) WMAC_REG(&r, off)

static void startup(void)
{
    // Selected ESP32-PICO-D4 reset values, captured before setting up RX.
    memset(&r, 0, sizeof(r));
    REG(0x080) = 0x1000000c;
    REG(0x09c) = 0x100;
    REG(0x114) = 0x00e00000;
    REG(0x810) = 0x00ffff00;
    REG(0xc5c) = 0x0fff0fff;
    REG(0xc6c) = 0xa5000c24;
    REG(0xcac) = 0x60;
    REG(0xd78) = 0x151;
    for (unsigned n = 0; n < 4; ++n) {
        REG(0xd8 + 4 * n) = 0x7960;
        REG(0xf8 + 4 * n) = 0x87800000;
    }
    wmac_configure(&r);
    assert(REG(0x080) == 0x10000000 && REG(0x09c) == 0x08000102);
    assert(REG(0x114) == 0x81400000 && !REG(0x810));
    assert(REG(0x118) == 0x400a0000 && REG(0x120) == REG(0x118));
    assert(REG(0x11c) == 0x3ffae000 && REG(0x124) == REG(0x11c));
    assert(REG(0x148) == 0x900 && REG(0x14c) == 0x3000 && REG(0x164) == 12);
    assert(REG(0xc5c) == 0xffff0fff && REG(0xc6c) == 0xa5802d24);
    assert(REG(0xc78) == 3 && REG(0xcac) == 0x40 && REG(0xd78) == 0x101);
    assert(REG(0x205c) == 0xc2000000 && !REG(0xc40) && WMAC_IRQ_MASK == 0x01e839e0);
    for (unsigned n = 0; n < 4; ++n) {
        assert(REG(0xd8 + 4 * n) == 0x7045);
        assert(REG(0xf8 + 4 * n) == (n < 2 ? 0x05000000 : 0));
    }

    // All 32 response bytes read back from the idle ESP-IDF station.
    static const uint8_t response[32] = {
        0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 6, 7, 0, 1, 2, 3,
        11, 11, 11, 11, 11, 11, 11, 11, 9, 9, 9, 9, 11, 11, 11, 9,
    };
    for (unsigned n = 0; n < sizeof(response); ++n) {
        uint32_t group = REG(0x400 + 4 * (n / 4));
        assert(((group >> (8 * (n % 4))) & 255) == response[n]);
    }
    // A queue owns its PHY parameters from launch, never during setup.
    for (unsigned i = 0; i < 8; ++i) {
        assert(!REG(0x125c - i * 60));
    }
    puts("PASS  ESP32 reset values, DMA bounds, RX policy and all 32 response rates");
    REG(0x2010) = 1;
    REG(0x2020) = 8;
    REG(0x2028) = REG(0x2060) = REG(0x2064) = UINT32_MAX;
    wmac_pair_tsf(&r, 51200);
    assert(REG(0x2010) == 0xc1 && REG(0x2020) == 0x80000008);
    assert(REG(0x2024) == 51200 && REG(0x2028) == 0);
    assert(REG(0x205c) == 0xc2000000 && !REG(0x2060) && !REG(0x2064));
    puts("PASS  Independent hardware timestamps for two AP beacons");
}

static void setup(void)
{
    memset(&r, 0xff, sizeof(r));
    wmac_configure(&r);
    assert(!REG(0xc40) && REG(0xc4c) == UINT32_MAX);
    assert(!(REG(0xd8) & 0x930) && (REG(0xd8) & 0x45) == 0x45);
    assert(!(REG(0x24) & 0x10000) && !(REG(0x2c) & 0x10000));
    assert(!(REG(0x64) & 0x10000) && !(REG(0x6c) & 0x10000));
    assert(REG(0xf8) == 0x0500ffff && REG(0x104) == 0xffff);
    assert(!REG(0x88) && REG(0x118) == 0x400a0000 && REG(0x124) == 0x3ffae000);
    assert(!REG(0x400) && REG(0x408) == 0x07060500 && REG(0x41c) == 0x090b0b0b);
    assert(REG(0xc54) == 0xffff0404 && REG(0x800) == 0x30000 && !REG(0x810));
    assert(REG(0x205c) == UINT32_MAX && !REG(0x2060) && !REG(0x2064));
    assert(REG(0x125c) == UINT32_MAX && REG(0x11e4) == UINT32_MAX);
    const uint8_t local[] = {2, 0x11, 0x22, 0xff, 0x44, 0x55};
    const uint8_t peer[] = {0xfe, 0xaa, 0xbb, 0xcc, 0xdd, 0xee};
    wmac_filter(&r, local, NULL);
    assert(REG(0) == 0xff221102 && REG(4) == 0x5544 && REG(0x40) == REG(0));
    assert((REG(0xd8) & 0x110) == 0x110);
    wmac_filter(&r, local, peer);
    assert(REG(0) == 0xccbbaafe && REG(4) == 0xeedd && REG(0x40) == 0xff221102);
    assert(REG(0x44) == 0x5544 && !(REG(0xd8) & 0x110));
    assert(REG(0x20) == UINT32_MAX && REG(0x60) == UINT32_MAX);
    assert((REG(0x24) & 0x1ffff) == 0x1ffff && (REG(0x64) & 0x1ffff) == 0x1ffff);
    assert(!(REG(0x2c) & 0x10000) && !(REG(0x6c) & 0x10000));

    assert(wmac_block_ack(&r, 0, peer, 5, 4095));
    assert(REG(0x250) == 0xc0005005 && REG(0x254) == REG(4) && REG(0x258) == REG(0));
    assert(REG(0x25c) == 0x80fff && !REG(0x260) && !REG(0x264));
    assert(!wmac_block_ack(&r, 0, peer, 16, 0) && !wmac_block_ack(&r, 0, peer, 1, 4096));
    assert(REG(0x250) == 0xc0005005);
    REG(0x260) = REG(0x264) = 1;
    assert(!wmac_block_ack(&r, WMAC_STA_BA_SLOTS, peer, 1, 0));
    assert(!wmac_block_ack(&r, UINT32_MAX, NULL, 0, 0));
    assert(wmac_block_ack(&r, 1, local, 6, 87));
    assert(REG(0x230) == 0xc0006005 && REG(0x234) == REG(0x44) && REG(0x238) == REG(0x40));
    assert(REG(0x23c) == 0x80057 && !REG(0x240) && !REG(0x244));
    assert(REG(0x250) == 0xc0005005 && REG(0x260) == 1 && REG(0x264) == 1);
    REG(0x240) = 0x80;
    REG(0x244) = 0x20;
    assert(!wmac_ap_block_ack(&r, 1, WMAC_AP_BA_SLOTS, peer, 1, 0));
    assert(!wmac_ap_block_ack(&r, 1, UINT32_MAX, NULL, 0, 0));
    assert(!wmac_ap_block_ack(&r, 2, 0, local, 0, 13));
    assert(wmac_ap_block_ack(&r, 0, 0, local, 0, 13));
    assert(REG(0x214) == 0x5544);
    assert(wmac_ap_block_ack(&r, 1, 0, local, 0, 13));
    assert(REG(0x214) == 0x15544);
    assert(wmac_ap_block_ack(&r, 1, 1, peer, 5, 4095));
    assert(wmac_ap_block_ack(&r, 1, 2, peer, 6, 0));
    assert(REG(0x210) == 0xc0000005 && REG(0x21c) == 0x8000d);
    assert(REG(0x1f0) == 0xc0005005 && REG(0x1fc) == 0x80fff);
    assert(REG(0x1d0) == 0xc0006005 && REG(0x1dc) == 0x80000);
    REG(0x1e0) = 3;
    assert(wmac_ap_block_ack(&r, 1, 1, NULL, 0, 0));
    assert(!REG(0x1f0) && REG(0x210) == 0xc0000005 && REG(0x1e0) == 3);
    assert(REG(0x250) == 0xc0005005 && REG(0x260) == 1 && REG(0x264) == 1);
    assert(wmac_block_ack(&r, 0, NULL, 0, 0));
    assert(!REG(0x250) && !REG(0x260) && !REG(0x264));
    assert(REG(0x230) == 0xc0006005 && REG(0x240) == 0x80 && REG(0x244) == 0x20);
    assert(wmac_block_ack(&r, 1, NULL, 0, 0));
    assert(!REG(0x230) && !REG(0x240) && !REG(0x244));
    assert(REG(0x210) == 0xc0000005 && REG(0x1d0) == 0xc0006005 && REG(0x1e0) == 3);
    puts("PASS  ESP32 defaults, station filters, scan policy and receive Block ACK registers");
}

static void keys(void)
{
    const uint8_t ap[] = {2, 3, 4, 0xfe, 6, 7};
    uint8_t material[17];
    for (unsigned i = 0; i < sizeof(material); ++i) {
        material[i] = i;
    }
    memset(&r, 0xff, sizeof(r));
    wmac_configure(&r);
    assert(!wmac_has_pairwise_key(&r) && REG(0x814) == 0xffffffe0);
    for (unsigned i = 0; i < 50; ++i) {
        assert(!REG(0x1400 + i * 4));
    }
    assert(!wmac_set_key(&r, 5, ap, WMAC_CCMP, material, NULL));
    assert(!wmac_set_key(&r, 4, ap, (wmac_cipher_t)0, material, NULL));
    assert(!wmac_set_key(&r, 4, ap, WMAC_CCMP, NULL, NULL));
    assert(REG(0x814) == 0xffffffe0 && REG(0x800) == 0x30000);
    for (unsigned slot = 0; slot < 5; ++slot) {
        unsigned start = 0x1400 + slot * 40;
        assert(wmac_set_key(&r, slot, ap, WMAC_CCMP, material + 1, NULL));
        assert(REG(start) == 0xfe040302);
        uint32_t mode = slot < 4 ? 0x00cc0706u | (slot << 30) : 0x004c0706u;
        assert(REG(start + 4) == mode);
        assert(REG(start + 8) == 0x04030201 && REG(start + 20) == 0x100f0e0d);
        assert(wmac_has_pairwise_key(&r) == (slot == 4));
    }
    assert(REG(0x814) == UINT32_MAX && REG(0x800) == 0x30103);
    REG(0x14b8) = REG(0x14c4) = UINT32_MAX;
    assert(wmac_set_key(&r, 4, ap, WMAC_TKIP, material, NULL));
    assert(REG(0x14a4) == 0x00480706 && REG(0x14a8) == 0x03020100);
    assert(!REG(0x14b8) && !REG(0x14c4) && REG(0x1408) == 0x04030201);
    wmac_clear_keys(&r);
    assert(!wmac_has_pairwise_key(&r) && REG(0x814) == 0xffffffe0);
    for (unsigned i = 0; i < 50; ++i) {
        assert(!REG(0x1400 + i * 4));
    }
    assert(REG(0x14c8) == UINT32_MAX && REG(0x800) == 0x30000);
    puts("PASS  ESP32 group and pairwise slots, cipher fields, rekey and selective erasure");
}

static void single(void)
{
    memset(&r, 0, sizeof(r));
    _Alignas(4) uint8_t ctrl[80] = {0xb0}, packet[160] = {0x88, 0x41};
    tx_dma_t tx = {0};
    tx_frame_t f = {ctrl, 34, 0}, data = {packet, 128, 0x1f};
    ht_link_t link = {.mcs = 0xff, .short20 = true,
                      .edca[WMM_BEST_EFFORT] = {3, 4, 10}, .edca[WMM_VOICE] = {2, 2, 3}};
    assert(!tx_dma_start(&r, &tx, TXQ_COUNT, &f, &link, 0, 0));
    f.len = 27;
    assert(!tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 0));
    f.len = 4095;
    assert(!tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 0));
    f.len = 34;
    f.payload++;
    assert(!tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 0));
    f.payload--;
    assert(!tx.busy[TXQ_CTRL] && !tx.seq.legacy && !REG(0xd20));
    REG(0xd1c) = 0xf0ffffff;
    assert(tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 6));
    const mac_desc_t *d = &tx.head[TXQ_CTRL];
    assert(d->buffer == ctrl && !d->next && d->control == 0xc0022042);
    assert(REG(0xd1c) == 0xf2c023ff && (REG(0xd20) & 0xfff00000) == 0xc1600000);
    assert((REG(0xd20) & 0xfffff) == ((uintptr_t)d & 0xfffff));
    assert(REG(0x1258) == 34 && REG(0x125c) == 32 && !REG(0x1268));
    assert(!tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 0));
    assert(tx.seq.legacy == 1);

    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 0, 9));
    assert(REG(0xd0c) == 0x030093ff && (REG(0xd10) & 0xfff00000) == 0xc1200000);
    assert(REG(0x11e0) == 0x0209f080 && REG(0x11e8) == 0x87008007);
    assert(REG(0x11ec) == 0x50080 && REG(0x11f0) == tx_ht_duration(0x1f, false));
    assert(tx.seq.qos[0] == 1 && tx.busy[TXQ_CTRL] && tx.busy[TXQ_DATA]);

    REG(0xcc8) = 3; // Other slots' interrupts do not belong to us.
    REG(0xcc0) = 0x60004;
    REG(0x1270) = 0x5000;
    tx_events_t e = tx_dma_events(&r);
    assert(e.done == 1 && e.errors == 0x40004);
    tx_completion_t c;
    assert(tx_dma_finish(&r, &tx, TXQ_CTRL, e, &c));
    assert(c.pmd == 0x5000 && !c.collision && !c.timeout && REG(0xcc4) == 1);
    assert(tx_dma_finish(&r, &tx, TXQ_DATA, e, &c));
    assert(!c.pmd && c.collision && c.timeout && REG(0xcbc) == 0x40004);
    assert(!(REG(0xd10) & 0xc0000000) && !tx_dma_finish(&r, &tx, TXQ_DATA, e, &c));
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 1, 9));
    assert(tx.seq.qos[0] == 1 && packet[1] == 0x49);
    puts("PASS  Control and data slots, HT20 SGI, status snapshots, error clearing and retries");

    tx.busy[TXQ_DATA] = false;
    packet[24] = 6;
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 0, UINT32_MAX));
    assert(REG(0xd0c) == 0x020033ff && tx.seq.qos[6] == 1);
    tx.busy[TXQ_DATA] = false;
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 2, UINT32_MAX));
    assert(REG(0xd0c) == 0x020073ff && tx.seq.qos[6] == 1);
    tx.busy[TXQ_DATA] = false;
    packet[24] = 5; // no video parameter
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 0, UINT32_MAX));
    assert(REG(0xd0c) == 0x0300f3ff && tx.seq.qos[5] == 1);
    puts("PASS  Station voice access, bounded retry contention and best-effort fallback");
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
    tx.busy[TXQ_DATA] = false;
    packet[22] = 1; // Same sequence, next fragment.
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 0, 9));
    assert(tx.seq.qos[5] == 1 && packet[22] == 1 && !(packet[1] & 8));
    tx.busy[TXQ_DATA] = false;
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &data, &link, 1, 9));
    assert(tx.seq.qos[5] == 1 && packet[22] == 1 && (packet[1] & 8));
    puts("PASS  DMA preserves the sequence number and fragment index through a retry");
#endif
}

static void broadcast_probe(void)
{
    memset(&r, 0, sizeof(r));
    _Alignas(4) uint8_t bytes[96] = {0x40};
    memset(bytes + 4, 0xff, 6);
    memset(bytes + 16, 0xff, 6);
    tx_dma_t tx = {.seq.legacy = 7};
    tx_frame_t frame = {bytes, 49, 0};
    ht_link_t legacy = {0};
    assert(tx_dma_start(&r, &tx, TXQ_CTRL, &frame, &legacy, 0, 0));
    assert((REG(0xd20) & 0xfff00000) == 0xc0600000); // No wait-for-ACK bit.
    assert(REG(0x1258) == 49 && !REG(0x1268));
    assert(bytes[22] == 0x70 && tx.seq.legacy == 8 && !tx.busy[TXQ_DATA]);
    puts("PASS  Broadcast probe uses the legacy control queue without waiting for an ACK");
}

static void protected_departure(void)
{
    memset(&r, 0, sizeof(r));
    // A software-sealed disassociation. Only the retry bit may change
    // after the first transmission, even when the sequence wraps.
    _Alignas(4) uint8_t bytes[96] = {0xa0, 0x40, [4] = 2, [24] = 7, [27] = 0x20};
    uint8_t expected[46];
    for (unsigned i = 32; i < sizeof(expected) - 4; ++i) {
        bytes[i] = i;
    }
    memcpy(expected, bytes, sizeof(expected));
    expected[22] = 0xf0;
    expected[23] = 0xff;
    tx_dma_t tx = {.seq.legacy = 4095};
    tx_frame_t frame = {bytes, sizeof(expected), TX_CCK_1};
    for (unsigned attempt = 0; attempt <= TX_RETRY_LIMIT; ++attempt) {
        assert(tx_dma_start(&r, &tx, TXQ_CTRL, &frame, &(ht_link_t){0}, attempt, UINT32_MAX));
        assert(!tx.seq.legacy && !memcmp(bytes, expected, sizeof(expected)));
        assert(REG(0x1258) == (3u << 23 | sizeof(expected)));
        assert(REG(0xd20) & (1u << 24)); // Wait for the receiver's ACK.
        expected[1] |= 8;
        bool last = attempt == TX_RETRY_LIMIT;
        REG(0x1270) = last ? 0 : 0x5064;
        tx_completion_t c;
        assert(tx_dma_finish(&r, &tx, TXQ_CTRL, (tx_events_t){.done = 1}, &c));
        assert(tx_result(c.pmd, false, attempt, TX_RETRY_LIMIT, 2, 2) ==
               (last ? TX_ACKED : TX_RETRY));
        assert(tx_result(c.pmd, false, attempt, TX_RETRY_LIMIT, 2, 3) != TX_RETRY);
    }
    puts("PASS  Station PMF departure retries preserve the sequence, CCMP header, ciphertext and MIC");
}

static void ap_keys(void)
{
    memset(&r, 0, sizeof(r));
    uint8_t tk[16] = {0x21};
    _Alignas(4) uint8_t bytes[96] = {8, 0x42, [4] = 2, [27] = 0x20};
    tx_frame_t frame = {bytes, 60, 0};
    assert(!wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 8, bytes + 4, tk));
    for (unsigned i = 4; i < 8; ++i) {
        tx_dma_t tx = {0};
        bytes[5] = i;
        assert(!tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, i, false, 0, 0));
        assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, i, bytes + 4, tk));
        assert(wmac_ap_key_enabled(&r, WMAC_AP_INTERFACE, i) &&
               tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, i, false, 0, 0));
        assert(REG(0x1258) == (i << 17 | 60) && (REG(0xd20) & (1u << 24)));
#ifdef CONFIG_CEDARMAC_FRAGMENT_TX
        tx.busy[TXQ_AP] = false;
        bytes[22] = 2;
        frame.len = 45; // 24-byte header, CCMP, one payload byte, FCS.
        assert(tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, i, false, 0, 0));
        assert(tx.seq.legacy == 1 && bytes[22] == 2);
        bytes[22] = 0;
#endif
        tx.busy[TXQ_AP] = false;
        bytes[0] = 0xc0;
        bytes[1] = 0x40;
        frame.len = 45;
        assert(!tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, i, false, 0, 0));
        ++frame.len;
        assert(tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, i, false, 0, 0));
        assert(REG(0x1258) == (3u << 23 | 46));
        bytes[0] = 8;
        bytes[1] = 0x42;
        frame.len = 60;
    }
    wmac_remove_ap_key(&r, WMAC_AP_INTERFACE, 6);
    assert(REG(0x814) == 0xb0 && !REG(0x1400 + 6 * 40 + 8));
    assert(REG(0x1400 + 5 * 40 + 8) == 0x21 && REG(0x1400 + 7 * 40 + 8) == 0x21);
    tx_dma_t tx = {0};
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 2, bytes + 4, tk) &&
           !tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, 2, false, 0, 0));
    memset(bytes + 4, 255, 6);
    assert(!tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, 2, false, 0, 0));
    bytes[27] = 0xa0;
    assert(!tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, 4, false, 0, 0));
    assert(tx_dma_ap(&r, &tx, &frame, WMAC_AP_INTERFACE, 2, false, 0, 0));
    assert(REG(0x1258) == (2u << 17 | 60) && !(REG(0xd20) & (1u << 24)));
    puts("PASS  SoftAP pairwise and group TX slots, key ID checks and selective removal");
}

static void ap_wmm(void)
{
    memset(&r, 0, sizeof(r));
    _Alignas(4) uint8_t p[96] = {0x88, 0x42, [4] = 2, [22] = 0xa0, [27] = 0xc0, [29] = 0x20};
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 4, p + 4, (uint8_t[16]){3}));
    const uint32_t initial[] = {0x0300f3ff, 0x0700f3ff, 0x020073ff, 0x020033ff};
    const uint32_t last[] = {0x0307f3ff, 0x0707f3ff, 0x0200f3ff, 0x020073ff};
    for (unsigned i = 0; i < 4; ++i) {
        p[24] = (uint8_t[]){0, 1, 5, 7}[i];
        p[1] = 0x42;
        tx_dma_t tx = {0};
        tx_frame_t f = {p, 60, 9};
        p[29] = 0x60;
        assert(!tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 0, UINT32_MAX));
        p[29] = 0x20;
        assert(tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 0, UINT32_MAX));
        assert(REG(0xd1c) == initial[i] && p[22] == 0xa0 && p[1] == 0x42);
        tx.busy[TXQ_CTRL] = false;
        assert(tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 3, UINT32_MAX));
        assert(REG(0xd1c) == last[i] && p[22] == 0xa0 && p[1] == 0x4a);
        tx = (tx_dma_t){0};
        p[24] |= WMM_EOSP;
        assert(tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 0, UINT32_MAX));
        assert(REG(0xd1c) == initial[i] && (p[24] & WMM_EOSP));
        p[24] &= ~WMM_EOSP;
    }
    puts("PASS  SoftAP WMM contention, QoS key ID offset and retry sequence preservation");
    for (unsigned rate = 16; rate < 32; ++rate) {
        tx_dma_t tx = {0};
        p[0] = 8;
        p[1] = 0x42;
        p[27] = 0x20;
        tx_frame_t f = {p, 60, rate};
        assert(!tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 0, 0)); // Legacy frame
        p[0] = 0x88;
        assert(tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, false, 0, 0));
        assert(REG(0x1258) == (60 | (rate << 12) | (4u << 17) | (1u << 25)));
        assert(REG(0x1260) == (0x07003c00u | (rate & 7) | ((rate & 8) << 28)));
        assert(REG(0x1268) == tx_ht_duration(rate, false));
        assert((REG(0xd20) & 0xfff00000u) == 0xc1200000u);
        tx.busy[TXQ_AP] = false;
        assert(tx_dma_ap(&r, &tx, &f, WMAC_AP_INTERFACE, 4, true, 0, 0));
        assert(REG(0x1260) == (0x07003c80u | (rate & 7) | ((rate & 8) << 28)));
    }
    puts("PASS  SoftAP HT20/40 unicast DMA, all MCS and guard intervals, key slot and normal ACK");
#ifdef CONFIG_CEDARMAC_AP_WDS
    tx_dma_t wds = {0};
    tx_frame_t four = {p, 72, 16};
    p[1] = 0x43;
    p[24] = 0x3e; // Address 4 is neither the TID nor part of the CCMP header.
    p[29] = 0xe0;
    p[30] = 5;
    p[35] = 0x60;
    assert(!tx_dma_ap(&r, &wds, &four, WMAC_AP_INTERFACE, 4, false, 0, UINT32_MAX));
    p[35] = 0x20;
    assert(tx_dma_ap(&r, &wds, &four, WMAC_AP_INTERFACE, 4, false, 0, UINT32_MAX));
    assert(REG(0xd1c) == initial[2] && p[24] == 0x3e && p[30] == 5);
    puts("PASS  SoftAP WDS DMA selects QoS and CCMP fields following address 4");
#endif
}

static void pair(void)
{
    memset(&r, 0, sizeof(r));
    _Alignas(4) uint8_t a[160] = { [4] = 0x88, [5] = 0x41 }, b[160] = { [4] = 0x88, [5] = 0x41 };
    tx_frame_t frames[] = {{a + 4, 101, 31}, {b + 4, 99, 31}};
    ht_link_t link = {.mcs = 255, .secondary = 1, .short40 = true};
    tx_dma_t tx = {0};
    tx.seq.qos[0] = 4095;
    mac_desc_t tail;
    b[28] = 2;
    assert(!tx_dma_aggregate(&r, &tx, &tail, frames, 2, &link, false, 0));
    assert(tx.seq.qos[0] == 4095 && !REG(0xd10));
    b[28] = 0;
    assert(tx_dma_aggregate(&r, &tx, &tail, frames, 2, &link, false, 0));
    const mac_desc_t *head = &tx.head[TXQ_DATA];
    assert(head->control == 0xa0069089 && head->buffer == a && head->next == &tail);
    assert(tail.control == 0xe0067087 && tail.buffer == b && !tail.next);
    assert(a[0] == 101 && a[3] == 0xff && b[0] == 99 && b[3] == 0);
    assert(a[26] == 0xf0 && a[27] == 0xff && b[26] == 0 && b[27] == 0);
    assert(tx.seq.qos[0] == 1);
    assert((REG(0xd10) & 0xfff00000) == 0xc2200000 && REG(0x11e8) == 0x8f00d387);
    assert(REG(0x11ec) == 0x500d3 && REG(0x11f0) == tx_ht_duration(31, true));
    REG(0xcc8) = 4;
    REG(0x11f8) = 0x123;
    REG(0x120c) = 4095;
    REG(0x1200) = 1;
    REG(0x11fc) = 2;
    tx_completion_t c;
    assert(tx_dma_finish(&r, &tx, TXQ_DATA, tx_dma_events(&r), &c));
    assert(c.pmd == 0x123 && c.ba_info == 4095 && c.ba_low == 1 && c.ba_high == 2);
    assert(REG(0xcc4) == 4);
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &frames[0], &link, 1, 0));
    assert(head->buffer == frames[0].payload && !head->next && head->control == 0xc0065085);
    assert(tx.seq.qos[0] == 1 && a[5] == 0x49 && a[26] == 0xf0 && a[27] == 0xff);
    puts("PASS  HT40 pair DMA, wrapped sequence, Block ACK snapshot and isolated member retry");
#ifdef CONFIG_CEDARMAC_WDS
    tx = (tx_dma_t){0};
    a[5] = b[5] = 0x43;
    a[28] = b[28] = 2; // Address 4, first byte
    b[34] = 1; // TID, after address 4
    assert(!tx_dma_aggregate(&r, &tx, &tail, frames, 2, &link, false, 0));
    b[34] = 0;
    assert(tx_dma_aggregate(&r, &tx, &tail, frames, 2, &link, false, 0));
    assert(tx.seq.qos[0] == 2 && !tx.seq.qos[2] && a[28] == 2 && b[28] == 2);
    puts("PASS  WDS aggregation and sequencing use the QoS field after address 4");
#ifdef CONFIG_CEDARMAC_AP_WDS
    tx = (tx_dma_t){0};
    a[8] = b[8] = 2;
    a[39] = b[39] = 0x20;
    a[28] = 0x3e;
    assert(wmac_set_ap_key(&r, WMAC_AP_INTERFACE, 4, a + 8, (uint8_t[16]){3}));
    assert(tx_dma_ap_aggregate(&r, &tx, &tail, frames, 2, &link, WMAC_AP_INTERFACE, 4, 0));
    assert(tx.busy[TXQ_AP] && a[28] == 0x3e && b[28] == 2);
#endif
#endif
}

static void aggregate(void)
{
    enum { MAX_FRAME = 1556, CAPACITY = 2 * (1600 + TX_DELIMITER) };
    _Alignas(4) uint8_t buf[CAPACITY] = {0};
    ht_link_t link = {.mcs = 255, .secondary = 1, .short40 = true, .ampdu_params = 7 << 2};
    tx_frame_t frames[TX_BA_LIMIT];
    mac_desc_t tail[TX_BA_LIMIT - 1];
    tx_packing_t p = {0};
    for (unsigned i = 0; i < TX_BA_LIMIT; ++i) {
        frames[i] = (tx_frame_t){buf + p.used + TX_DELIMITER, 91 + i, 31};
        frames[i].payload[0] = 0x88;
        frames[i].payload[1] = 0x41;
        frames[i].payload[26] = 23 + i;
        assert(tx_dma_room(&p, &frames[i], &link, sizeof(buf), MAX_FRAME));
        assert(!(p.used & 3) && p.wire == (i + 1) * 300);
    }

    // Failure at the very last member must leave every sequence untouched.
    memset(&r, 0, sizeof(r));
    tx_dma_t tx = {0};
    tx.seq.qos[0] = 4093;
    frames[7].payload[1] = 1;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, false, 0));
    frames[7].payload[1] = 0x41;
    frames[7].rate--;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, false, 0));
    frames[7].rate++;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 9, &link, false, 0));
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 1, &link, false, 0));
    assert(!tx_dma_aggregate(&r, &tx, NULL, frames, 8, &link, false, 0));
    assert(!tx_dma_aggregate(&r, &tx, tail, NULL, 8, &link, false, 0));
    // Each MPDU is legal in isolation, but three full MPDUs overflow
    // the aggregate length field. Reject before modifying any member.
    _Alignas(4) uint8_t large[3][TX_DELIMITER + MAX_FRAME + TX_TAILROOM] = {0};
    tx_frame_t oversized[3];
    for (unsigned i = 0; i < 3; ++i) {
        large[i][TX_DELIMITER] = 0x88;
        oversized[i] = (tx_frame_t){large[i] + TX_DELIMITER, MAX_FRAME, 31};
    }
    assert(!tx_dma_aggregate(&r, &tx, tail, oversized, 3, &link, false, 0));
    assert(!large[0][0] && !oversized[0].payload[22] && !tx.busy[TXQ_DATA]);
    assert(tx.seq.qos[0] == 4093 && !REG(0xd10) && !frames[0].payload[22]);

    assert(tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, false, 0));
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, false, 0));
    assert(tx.seq.qos[0] == 5);
    assert((REG(0x11ec) & 4095) == 7 * 300 + 4 + 98);
    mac_desc_t *d = &tx.head[TXQ_DATA];
    for (unsigned i = 0; i < TX_BA_LIMIT; ++i) {
        unsigned seq = (4093 + i) & 4095;
        assert(d && d->buffer == frames[i].payload - TX_DELIMITER && !((uintptr_t)d->buffer & 3));
        assert(d->buffer[3] == (uint8_t)seq);
        assert(frames[i].payload[22] == (uint8_t)(seq << 4) && frames[i].payload[23] == seq >> 4);
        assert(d->control & DMA_MEMBER_START);
        assert(!!(d->control & DMA_END) == (i + 1 == TX_BA_LIMIT));
        if (d->next) {
            assert(d->buffer + (d->control & DMA_CAPACITY_MASK) <= d->next->buffer);
        }
        d = d->next;
    }
    assert(!d);

    // A lost Block ACK permits a single HT retry of the whole burst.
    // Reject an inconsistent sequence before modifying any member.
    tx_completion_t c;
    assert(tx_dma_finish(&r, &tx, TXQ_DATA, (tx_events_t){.errors = 4}, &c));
    frames[7].payload[22] ^= 16;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, true, 0));
    assert(!tx.busy[TXQ_DATA] && tx.seq.qos[0] == 5 && frames[0].payload[1] == 0x41);
    frames[7].payload[22] ^= 16;
    for (unsigned i = 0; i < TX_BA_LIMIT; ++i) {
        frames[i].rate = TX_HT;
    }
    assert(tx_dma_aggregate(&r, &tx, tail, frames, 8, &link, true, 0));
    assert(tx.seq.qos[0] == 5 && ((REG(0x11e0) >> 12) & 31) == TX_HT);
    d = &tx.head[TXQ_DATA];
    for (unsigned i = 0; i < TX_BA_LIMIT; ++i) {
        unsigned seq = (4093 + i) & 4095;
        assert(d && d->buffer[3] == (uint8_t)seq);
        assert(frames[i].payload[22] == (uint8_t)(seq << 4) && frames[i].payload[23] == seq >> 4);
        assert(frames[i].payload[1] == 0x49 && frames[i].payload[26] == 23 + i);
        frames[i].rate = 31;
        d = d->next;
    }
    assert(!d);
    puts("PASS  HT retry reuses all original sequence and packet numbers across wrap");

    assert(tx_dma_finish(&r, &tx, TXQ_DATA, (tx_events_t){.errors = 4}, &c));
    link.edca[WMM_VOICE] = (wmm_edca_t){.aifsn = 2, .cw_min = 2, .cw_max = 3};
    frames[0].payload[24] = 6;
    frames[1].payload[24] = 7; // Same AC, distinct TIDs.
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 2, &link, false, 7));
    frames[1].payload[24] = 0x86;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 2, &link, false, 7));
    frames[0].payload[24] = frames[1].payload[24] = 8;
    assert(!tx_dma_aggregate(&r, &tx, tail, frames, 2, &link, false, 7));
    assert(!tx.seq.qos[6] && !tx.seq.qos[7] && !tx.busy[TXQ_DATA]);
    tx.seq.qos[6] = 4095;
    frames[0].payload[24] = frames[1].payload[24] = 6;
    assert(tx_dma_aggregate(&r, &tx, tail, frames, 2, &link, false, 7));
    assert(tx.seq.qos[6] == 1 && tx.seq.qos[0] == 5 && !tx.seq.qos[7]);
    assert((REG(0xd0c) & 0x0f3fffffu) == tx_ac_access(&link, WMM_VOICE, 0, 7));
    assert(tx_dma_finish(&r, &tx, TXQ_DATA, (tx_events_t){.errors = 4}, &c));
    assert(tx_dma_aggregate(&r, &tx, tail, frames, 2, &link, true, 7));
    assert(tx.seq.qos[6] == 1 && tx.seq.qos[0] == 5);
    assert((REG(0xd0c) & 0x0f3fffffu) == tx_ac_access(&link, WMM_VOICE, 1, 7));
    puts("PASS  One TID per A-MPDU with separate sequence space and negotiated AC on retry");

    // Test the two independent limits before fetching a new packet.
    p = (tx_packing_t){0};
    tx_frame_t full = {.len = MAX_FRAME, .rate = 31};
    assert(tx_dma_room(&p, &full, &link, CAPACITY, MAX_FRAME));
    assert(p.used == MAX_FRAME + TX_DELIMITER + TX_TAILROOM);
    assert(!tx_dma_room(&p, &full, &link, CAPACITY, MAX_FRAME));
    p = (tx_packing_t){.wire = 4095 - 300 - 4 - MAX_FRAME};
    assert(tx_dma_room(&p, &frames[0], &link, CAPACITY, MAX_FRAME));
    assert(!tx_dma_room(&p, &frames[1], &link, CAPACITY, MAX_FRAME));
    assert(p.wire == 4095 - 4 - MAX_FRAME);
    // An exact fit reserves the final tailroom. A single missing byte
    // must prevent dequeue, with both offsets unchanged.
    size_t two = 2 * (TX_DELIMITER + MAX_FRAME + TX_TAILROOM);
    p = (tx_packing_t){0};
    assert(!tx_dma_room(&p, &full, &link, two - 1, MAX_FRAME) && !p.wire && !p.used);
    assert(tx_dma_room(&p, &full, &link, two, MAX_FRAME));
    p = (tx_packing_t){.used = SIZE_MAX};
    assert(!tx_dma_room(&p, &full, &link, CAPACITY, MAX_FRAME));
    puts("PASS  Eight-member TX DMA, negotiated spacing, sequence wrap, length and buffer limits");
}

int main(void)
{
    startup();
    setup();
    keys();
    single();
    broadcast_probe();
    protected_departure();
    ap_keys();
    ap_wmm();
    pair();
    aggregate();
}
