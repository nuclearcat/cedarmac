// SPDX-License-Identifier: MIT
// ESP32-S3 and ESP32-C3 register layout, receive vector and transmit queue.
#include "cedarmac_time.h"
#include "rx_dma.h"
#include "rx_info.h"
#include "tx_dma.h"
#include "wmac.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static wmac_t r;
#define REG(off) WMAC_REG(&r, off)

static void put(uint8_t *p, uint32_t v)
{
    memcpy(p, &v, 4);
}

static void registers(void)
{
    memset(&r, 0, sizeof(r));
    REG(0x09c) = 0x00800100;
    wmac_configure(&r);
    assert(REG(0x09c) == 0x08100201 && REG(0x118) == 0x81400000);
#ifdef CONFIG_IDF_TARGET_ESP32C3
    assert(REG(0xc5c) == 0xe0000 && REG(0xc60) == 0x80000);
#else
    assert(REG(0xc5c) == 0xf8000 && REG(0xc60) == 0x84000);
#endif
    assert(REG(0xc64) == 0x3fc00000 && REG(0xc6c) == 0x9080a300);
    assert(REG(0xc40) == UINT32_MAX && !REG(0xc34));
    assert(REG(0x2034) == 0xc0000000 && REG(0x200c) == 0x20);
    assert(REG(0x40c) == 0x19191919 && REG(0x404) == 0x90a0b && REG(0x414) == 0x50100);
    assert(REG(0x800) == 0x30000 && REG(0x840) == 0x19);
    for (unsigned n = 0; n < 4; ++n) {
        assert(REG(0xd8 + 4 * n) == 0x45);
        assert(REG(0x100 + 4 * n) == (n < 2 ? 0x05000000 : 0));
    }
    wmac_monitor(&r, true, 0xff800000);
    assert(REG(0xe4) == 0xf0e0 && REG(0x10c) == 0xff800000);
    const uint8_t peer[6] = {2, 1, 2, 3, 4, 5};
    assert(wmac_block_ack(&r, 1, peer, 3, 7));
    assert(REG(0x250) == 0xc0003005 && REG(0x25c) == ((64u << 13) | 7));
}

static void vector(void)
{
    uint8_t v[RX_PREFIX] = {0};
    assert(RX_PREFIX == 44);
    put(v, 0x80c20bcc);
    put(v + 8, 0xcf0b0000);
    put(v + 12, 0x00c86707);
    put(v + 28, 0x75200000);
    wifi_pkt_rx_ctrl_t info;
    rx_info(&info, v, 11, 0, 1);
    assert(info.rssi == -52 && info.rate == 11 && info.timestamp == 0xc86707 && !info.ant);
    uint64_t t, ack;
    assert(rx_time(v, &t));
    assert(t == UINT64_C(0xc86707) * 640 + 0x4f * 8 + (2048 - 0x752) - 13312);

    assert(!rx_ack_time(v, &ack)); // No response time written
    put(v + 36, 0x00c86707 + 60);
    put(v + 40, 0x85);
    assert(rx_ack_time(v, &ack) && ack == UINT64_C(0xc86743) * 640 + 5 * 8 - 5120);
    put(v + 36, 0x00c86707 - 60); // Left over from an earlier frame
    assert(!rx_ack_time(v, &ack));
    put(v + 36, 0x00c86707 + 60);
    put(v + 40, 80); // Not a possible tick
    assert(!rx_ack_time(v, &ack));
    put(v + 40, 5);
    v[1] = 0x20; // 1 Mbps DSSS
    assert(!rx_time(v, &t) && !rx_ack_time(v, &ack));
}

static void exchange(void)
{
    static _Alignas(4) uint8_t payload[128] = {0xc0, 0, 0, 0, 2, 1, 2, 3, 4, 5};
    tx_dma_t tx = {0};
    ht_link_t link = {0};
    tx_frame_t f = {.payload = payload, .len = 32, .rate = 11};
    memset(&r, 0, sizeof(r));
    assert(tx_dma_start(&r, &tx, TXQ_CTRL, &f, &link, 0, 0));
    assert((REG(0xd08) & 0xfff00000) == (0xc1600000 | ((uintptr_t)tx.head & 0)));
    assert(REG(0x12f8) == (32 | (11 << 12)) && !REG(0x12fc) && !REG(0x1318));
    assert(REG(0x1310) == (0x30400000 | 32) && REG(0x1314) == (0x400000 | (11 << 6) | 0x20));

    REG(0x1338) = 0x0058e2c1;
    REG(0x133c) = 0x0058c041;
    REG(0x1340) = 0x8bc7a586;
    REG(0xcb0) = 1;
    tx_completion_t out;
    assert(tx_dma_finish(&r, &tx, TXQ_CTRL, tx_dma_events(&r), &out));
    assert(out.timed && REG(0xcac) == 1);
    assert(out.sent == UINT64_C(0x58e2c1) * 640 + 0x41 * 8 - 5120);
    assert(out.acked == UINT64_C(0x58e2f1) * 640 + 6 * 8 + (2048 - 0x74b) - 13312);

    // An HT frame at MCS7 gets 24 Mbps responses. Queue 2 is two strides down.
    payload[0] = 8;
    f.rate = TX_HT + 7;
    assert(tx_dma_start(&r, &tx, TXQ_DATA, &f, &link, 0, 0));
    assert(REG(0x1314 - 152) == (0x400000 | (9 << 6) | 0x20));
    assert(REG(0x1300 - 152) == (0x07000000 | (32 << 8) | 7) && REG(0x1310 - 152) == (0x70400000 | 32));
}

// Each member's metadata has two words. Captured from ESP-IDF's driver:
// length 0x43a, sequence number 0xe7 and no extra delimiters.
static void aggregate(void)
{
    static _Alignas(4) uint8_t bytes[2][TX_PREFIX + 0x43c + TX_TAILROOM];
    tx_dma_t tx = {.seq.qos = {0x2e7}};
    mac_desc_t tail;
    ht_link_t link = {.mcs = 0xff, .ampdu_params = 7 << 2};
    tx_frame_t f[2];
    for (unsigned i = 0; i < 2; ++i) {
        f[i] = (tx_frame_t){.payload = bytes[i] + TX_PREFIX, .len = i ? 100 : 0x43a, .rate = TX_HT + 7};
        f[i].payload[0] = 0x88;
    }
    memset(&r, 0, sizeof(r));
    assert(tx_dma_aggregate(&r, &tx, &tail, f, 2, &link, false, 0));
    uint32_t words[2];
    memcpy(words, tx.head[TXQ_DATA].buffer, 8);
    assert(words[0] == 0x00e7043a && !words[1]);
    assert(((tx.head[TXQ_DATA].control >> 12) & 0xfff) == 0x442);
    memcpy(words, tail.buffer, 8);
    assert(words[0] == 0x00e80064 && !words[1]);
    // One 4-byte delimiter per member on air, whatever the metadata's size.
    assert((REG(0x1310 - 152) & 0xffff) == 4 + 0x43c + 4 + 100);

    // A short frame needs empty delimiters before the next may start.
    tx_member_t m = tx_member_layout(94, 0x3ff, TX_HT + 7, &link, false);
    assert(m.prefix[0] == 0x00ff005e && m.prefix[1] && m.span == 4 * (25 + m.prefix[1]));
}

int main(void)
{
    registers();
    vector();
    exchange();
    aggregate();
#ifdef CONFIG_IDF_TARGET_ESP32C3
    puts("PASS  ESP32-C3 register layout, receive vector, transmit queue, aggregates and precise frame times");
#else
    puts("PASS  ESP32-S3 register layout, receive vector, transmit queue, aggregates and precise frame times");
#endif
}
