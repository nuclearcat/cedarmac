// SPDX-License-Identifier: MIT
#include "now_frame.h"
#include "tx_dma.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static wmac_t mac;
static tx_dma_t tx;
static _Alignas(4) uint8_t frame[1600];
static uint8_t local[] = {2, 0, 0, 0, 0, 1}, peer[] = {2, 1, 2, 3, 4, 5};
static const uint8_t key[16] = {5, 4, 3, 2, 1};
#define REG(offset) WMAC_REG(&mac, offset)

static void finish(bool timeout)
{
    REG(0xcc8) = timeout ? 7 : 15;
    REG(0xcc0) = 7 | (timeout ? (8u << 16) : 0);
    tx_events_t e = tx_dma_now_events(&mac);
    assert(e.done == (timeout ? 0 : 8));
    assert(e.errors == (timeout ? (8u << 16) : 0));
    tx_completion_t status;
    assert(tx_dma_finish(&mac, &tx, TXQ_NOW, e, &status));
    assert(status.timeout == timeout && !status.collision && !tx.busy[TXQ_NOW]);
    assert(!tx_dma_finish(&mac, &tx, TXQ_NOW, e, &status));
    assert(tx_dma_events(&mac).done == 5);
    assert(tx_dma_ap_events(&mac).done == (WMAC_AP_INTERFACE ? 2 : 1));
}

static void transmit(unsigned iface, unsigned slot)
{
    uint8_t data[1470] = {1};
    size_t n = now_encode(frame, sizeof(frame), local, peer, now_oui, 1, data, sizeof(data));
    assert(n == NOW_FRAME);
    bool secure = slot < WMAC_NOW_KEYS;
    if (secure) {
        frame[1] = 0x40;
        memmove(frame + 32, frame + 24, n - 24);
        memset(frame + 24, 0, 8);
        frame[27] = 0xe0;
        n += 16;
    }
    tx_frame_t packet = {.payload = frame, .len = n + 4, .rate = 0};
    assert(!tx_dma_now(&mac, &tx, &packet, iface, secure ? WMAC_NOW_CLEAR : 0, 0, 7));
    assert(tx_dma_now(&mac, &tx, &packet, iface, slot, 0, 7));
    assert(!tx_dma_now(&mac, &tx, &packet, iface, slot, 0, 7));
    assert(REG(0xd20 - 8 * 3) & 0xc0000000);
    assert(((REG(0xd1c - 8 * 3) >> 12) & 1023) == 3);
    assert(REG(0x1258 - 60 * 3) ==
           (n + 4 + (secure ? ((24 - slot) << 17) + (iface << 23) : 0)));
    assert(!REG(0xd20) && !REG(0xd18) && !REG(0xd10));
    uint8_t seq[2] = {frame[22], frame[23]};
    finish(true);
    for (unsigned retry = 1; retry <= TX_NOW_RETRY_LIMIT; ++retry) {
        assert(tx_dma_now(&mac, &tx, &packet, iface, slot, retry, UINT32_MAX));
        assert(((REG(0xd1c - 8 * 3) >> 12) & 1023) == (1u << (4 + retry)) - 1);
        assert(!memcmp(frame + 22, seq, 2) && (frame[1] & 8));
        finish(false);
    }
    assert(!tx_dma_now(&mac, &tx, &packet, iface, slot, TX_NOW_RETRY_LIMIT + 1, 7));
    frame[4] |= 1;
    assert(!tx_dma_now(&mac, &tx, &packet, iface, slot, 1, 7));
    frame[4] &= ~1;
    frame[4] ^= 2;
    if (secure) {
        assert(!tx_dma_now(&mac, &tx, &packet, iface, slot, 1, 7));
        frame[4] ^= 2;
        wmac_remove_now_key(&mac, slot);
        assert(!tx_dma_now(&mac, &tx, &packet, iface, slot, 1, 7));
    }
}

static void raw(void)
{
    memset(frame, 0, sizeof(frame));
    frame[0] = 0xd0;
    frame[4] = 2;
    frame[22] = 0x70;
    frame[23] = 0x25;
    tx_frame_t packet = {frame, 1504, 11};
    tx.seq.legacy = 4095;
    assert(tx_dma_raw(&mac, &tx, &packet, 0, false, false, 0, 1));
    assert(REG(0xd20 - 8 * 3) & (1u << 24));
    assert(tx.seq.legacy == 4095 && frame[22] == 0x70 && frame[23] == 0x25);
    assert(REG(0x1258 - 60 * 3) == (1504 | (11 << 12)));
    assert(!tx_dma_raw(&mac, &tx, &packet, 0, false, false, 0, 1));
    finish(true);
    assert(tx_dma_raw(&mac, &tx, &packet, 0, false, false, 1, 1));
    assert(frame[22] == 0x70 && frame[23] == 0x25 && frame[1] == 8);
    finish(false);
    assert(tx_dma_raw(&mac, &tx, &packet, WMAC_AP_INTERFACE, true, true, 0, 1));
    assert(!(REG(0xd20 - 8 * 3) & (1u << 24)));
    assert(!tx.seq.legacy && frame[22] == 0xf0 && frame[23] == 0xff && !frame[1]);
    finish(false);
    frame[1] = 0x40;
    assert(!tx_dma_raw(&mac, &tx, &packet, 0, true, false, 0, 1));
    puts("PASS  Raw DMA sequence ownership, retry, wrap and shared transmit slot");
}

int main(void)
{
    wmac_configure(&mac);
    raw();
    assert(wmac_set_key(&mac, 4, peer, WMAC_CCMP, key, NULL));
    if (WMAC_AP_INTERFACE) {
        assert(wmac_set_ap_key(&mac, WMAC_AP_INTERFACE, 7, local, key));
    }
    uint32_t active = REG(0x814);
    assert(wmac_now_index(WMAC_NOW_CLEAR) == UINT32_MAX);
    assert(!wmac_set_now_key(&mac, 0, WMAC_NOW_CLEAR, peer, key));
    assert(!wmac_set_now_key(&mac, 2, 0, peer, key));
    assert(!wmac_set_now_key(&mac, 0, 0, now_broadcast, key));
    for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
        unsigned iface = WMAC_AP_INTERFACE && (i & 1);
        peer[5] = 6 + i;
        assert(wmac_set_now_key(&mac, iface, i, peer, key));
        assert(wmac_now_key_matches(&mac, iface, i, peer));
        assert(!wmac_now_key_matches(&mac, !iface, i, peer));
        assert(REG(0x1404 + 40 * (24 - i)) >> 16 == (0xc06c | (iface << 8)));
    }
    assert(REG(0x814) == (active | (63u << 19)));
    transmit(0, WMAC_NOW_CLEAR);
    for (unsigned i = 0; i < WMAC_NOW_KEYS; ++i) {
        peer[5] = 6 + i;
        transmit(WMAC_AP_INTERFACE && (i & 1), i);
        for (int n = 0; n < 40; n += 4) {
            assert(!REG(0x1400 + 40 * (24 - i) + n));
        }
    }
    assert(REG(0x814) == active && wmac_has_pairwise_key(&mac));
    puts("PASS  ESP-NOW hardware key separation, slot 3 TX, completion masks and safe retries");
}
