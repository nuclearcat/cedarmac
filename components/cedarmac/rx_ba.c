// SPDX-License-Identifier: MIT
#include "rx_ba.h"
#include "dot11.h"

rx_ba_t *rx_ba_find(rx_ba_t *slots, unsigned count, uint8_t aid, uint8_t tid)
{
    for (unsigned i = 0; i < count; ++i) {
        if (slots[i].window.size && slots[i].aid == aid && slots[i].tid == tid) {
            return &slots[i];
        }
    }
    return NULL;
}

void rx_ba_clear(rx_ba_t *ba, rx_ba_config_t configure)
{
    if (ba->window.size) {
        configure(ba->slot, NULL, ba->tid, 0);
        rx_window_clear(&ba->window);
    }
}

// A live link can retire or replace an agreement before the gap timeout.
// Disconnect and deinit call rx_ba_clear directly to discard queued frames.
void rx_ba_finish(rx_ba_t *ba, rx_ba_config_t configure, int64_t now)
{
    rx_window_t *w = &ba->window;
    if (w->queued) {
        rx_window_bar(w, w->head + w->size, now);
    }
    rx_ba_clear(ba, configure);
}

rx_ba_t *rx_ba_answer(const rx_ba_policy_t *p, uint8_t aid, const uint8_t *f,
                      uint8_t *body, int64_t now)
{
    uint16_t params = le16(f + 27), start = le16(f + 31) >> 4;
    uint8_t tid = (params >> 2) & 15, token = f[26];
    // Look for the same peer and TID before using a free slot. A retry
    // must not replace an active window or rewind its sequence number.
    rx_ba_t *ba = rx_ba_find(p->slots, p->count, aid, tid);
    for (unsigned i = 0; !ba && i < p->count; ++i) {
        if (!p->slots[i].window.size) {
            ba = &p->slots[i];
        }
    }
    bool accepted = false, created = false;
    if (ba && p->configure && (params & 2) && tid < 8 && !(f[31] & 15)) {
        if (ba->window.size && ba->token == token && ba->start == start) {
            accepted = true;
        } else {
            // Releasing a pending MPDU can reuse the buffer that holds
            // a decrypted management frame. Save the request first.
            uint8_t peer[6];
            memcpy(peer, f + TA, sizeof(peer));
            uint16_t timeout = le16(f + 29);
            rx_ba_finish(ba, p->configure, now);
            unsigned slot = ba - p->slots;
            if (p->configure(slot, peer, tid, start)) {
                *ba = (rx_ba_t){.tid = tid, .token = token, .aid = aid, .slot = slot,
                                .start = start, .timeout_tu = timeout, .last_ms = now};
                rx_window_start(&ba->window, start, params >> 6, p->release, p->ctx);
                accepted = created = true;
            }
        }
    }
    body[0] = 3;
    body[1] = 1; // ADDBA response
    body[2] = token;
    put16(body + 3, accepted ? 0 : 37);
    uint16_t result = params & 0x3e; // TID and policy, no A-MSDU within A-MPDU
    if (accepted) {
        result |= ba->window.size << 6;
    }
    put16(body + 5, result);
    put16(body + 7, accepted ? ba->timeout_tu : 0);
    return created ? ba : NULL;
}

void rx_ba_bar(rx_ba_t *ba, uint16_t control, uint16_t start, int64_t now)
{
    // Only a single-TID compressed Block ACK request.
    if (ba && (control & 0x0ffe) == 4 && !(start & 15)) {
        ba->last_ms = now;
        rx_window_bar(&ba->window, start >> 4, now);
    }
}

bool rx_ba_poll(rx_ba_t *ba, int64_t now)
{
    if (!ba->window.size) {
        return false;
    }
    rx_window_poll(&ba->window, now);
    return ba->timeout_tu && now - ba->last_ms >= (ba->timeout_tu * 1024u + 999) / 1000u;
}
