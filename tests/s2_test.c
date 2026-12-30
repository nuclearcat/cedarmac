// SPDX-License-Identifier: MIT
// ESP32-S2 register layout and receive vector. Built for that target only.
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
    // Literal offsets, as in wmac_test.c. The original chip's are unused.
    memset(&r, 0, sizeof(r));
    REG(0x0a4) = 0x00800100;
    wmac_configure(&r);
    assert(REG(0x0a4) == 0x08100201 && REG(0x124) == 0x81400000);
    assert(REG(0x128) == 0x400a0000 && REG(0x130) == 0x400a0000);
    assert(REG(0x12c) == 0x3ffae000 && REG(0x134) == 0x3ffae000);
    assert(!REG(0x118) && !REG(0x148) && !REG(0x14c) && !REG(0x164));
    assert(REG(0xc40) == UINT32_MAX && !REG(0xc34));
    assert(REG(0x2054) == 0xc2000000 && REG(0x2014) == 0x80);
    assert(!REG(0x418) && REG(0x420) == 0x090b0b0b && REG(0x444) == 0x090b0b0b);
    for (unsigned n = 0; n < 4; ++n) {
        assert(REG(0xe0 + 4 * n) == 0x45);
        assert(REG(0x108 + 4 * n) == (n < 2 ? 0x05000000 : 0));
    }
    wmac_monitor(&r, true, 0xff800000);
    assert(REG(0xec) == 0xf0e0 && REG(0x114) == 0xff800000);
    wmac_monitor(&r, false, 0xff800000);
    assert(REG(0xec) == 0x700f && !REG(0x114));
}

static void vector(void)
{
    // Receive vector words from a 6 Mbps frame captured on an S2FNR2.
    uint8_t v[RX_PREFIX] = {0};
    put(v, 0x80c20bcc);
    put(v + 8, 0xcf0b0000);
    put(v + 12, 0x00c86707);
    put(v + 24, 0x75200000);
    wifi_pkt_rx_ctrl_t info;
    rx_info(&info, v, 11, 0, 1);
    assert(info.rssi == -52 && info.rate == 11 && info.timestamp == 0xc86707 && !info.ant);
    uint64_t t = 0, before;
    assert(rx_time(v, &t));
    assert(t == UINT64_C(0xc86707) * 640 + 0x4f * 8 + (2048 - 0x752) - 13312);

    before = t;
    v[11] = 0xce; // One 80 MHz tick earlier
    assert(rx_time(v, &t) && cedarmac_time_diff(t, before) == -8);
    v[11] = 0xd0; // Not a possible tick
    assert(!rx_time(v, &t));
    v[11] = 0xcf;
    put(v + 12, 3); // Before the first preamble after a wrap
    assert(rx_time(v, &t) && t < CEDARMAC_TIME_SPAN && t > CEDARMAC_TIME_SPAN - 13312);
    before = t;
    put(v + 12, 103);
    assert(rx_time(v, &t) && cedarmac_time_diff(t, before) == 64000);
    v[1] = 0x20; // 1 Mbps DSSS
    assert(!rx_time(v, &t));
}

static void exchange(void)
{
    // Composed register values for one 6 Mbps exchange, 48 us apart.
    // Queue 0 has the highest addresses.
    tx_dma_t tx = {.busy = {[TXQ_CTRL] = true}};
    tx_completion_t out;
    memset(&r, 0, sizeof(r));
    REG(0x1258) = 11 << 12;
    REG(0x1288) = 0x0058e2c1;
    REG(0x128c) = 0x0058c041;
    REG(0x1290) = 0x8bc7a586;
    REG(0xca8) = 1;
    assert(tx_dma_finish(&r, &tx, TXQ_CTRL, tx_dma_events(&r), &out));
    assert(out.timed && REG(0xca4) == 1);
    assert(out.sent == UINT64_C(0x58e2c1) * 640 + 0x41 * 8 - 5120);
    assert(out.acked == UINT64_C(0x58e2f1) * 640 + 6 * 8 + (2048 - 0x74b) - 13312);

    REG(0x1270) = 0x5000; // No ACK
    tx.busy[TXQ_CTRL] = true;
    assert(tx_dma_finish(&r, &tx, TXQ_CTRL, tx_dma_events(&r), &out) && !out.timed);
    REG(0x1270) = 0;
    REG(0x1258) = 0; // 1 Mbps DSSS
    tx.busy[TXQ_CTRL] = true;
    assert(tx_dma_finish(&r, &tx, TXQ_CTRL, tx_dma_events(&r), &out) && !out.timed);
}

int main(void)
{
    registers();
    vector();
    exchange();
    puts("PASS  ESP32-S2 register layout, receive vector and precise frame times");
}
