// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// One partial unicast MSDU per peer. There is no buffer on an idle link.
enum { FRAGMENT_LIFETIME_MS = 512, FRAGMENT_MAX_LLC = 1508 };
typedef struct {
    int64_t until_ms;
    uint64_t pn;
    uint32_t epoch;
    uint16_t sequence, length;
    uint8_t addresses[18], flags, type, tid;
    uint8_t body[FRAGMENT_MAX_LLC];
} fragment_rx_t;

static inline bool fragmented(const uint8_t *f)
{
    return (f[1] & 4) || (f[22] & 15);
}

// Call after the MAC header length check, before decrypting the MPDU.
bool fragment_eligible(const uint8_t *f, size_t len, bool aggregate);
void fragment_clear(fragment_rx_t **slot);
void fragment_expire(fragment_rx_t **slot, int64_t now_ms);
// Supply only accepted plaintext, after normal per-MPDU integrity and
// replay checks. A complete MSDU passes to the caller, which must free it.
fragment_rx_t *fragment_receive(fragment_rx_t **slot, const uint8_t *frame,
                                const uint8_t *body, size_t length, uint32_t epoch, int64_t now_ms);

// Keep only the unsent plaintext. The caller owns one DMA buffer and
// advances it after each ACK, protecting the next MPDU independently.
typedef struct fragment_tx fragment_tx_t;
size_t fragment_tx_start(fragment_tx_t **slot, uint8_t *f, size_t len, bool ccmp, unsigned threshold);
size_t fragment_tx_next(fragment_tx_t **slot, uint8_t *f);
void fragment_tx_clear(fragment_tx_t **slot);
