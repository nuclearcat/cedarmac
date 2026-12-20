// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { BA_IDLE, BA_WAIT, BA_BACKOFF, BA_ACTIVE, BA_STOPPED };
typedef struct {
    uint8_t state, token, window, attempts, misses;
    uint16_t timeout_tu;
    int64_t last_ms;
} tx_ba_t;

// Build a nine-byte immediate ADDBA request. Commit the returned state
// only after the caller has queued the action successfully.
tx_ba_t tx_ba_request(const tx_ba_t *tx, uint8_t tid, uint16_t seq, uint8_t *body, int64_t now);
// The caller validates peer, protection, action, length and TID.
// True means the caller should send a DELBA to the recipient.
bool tx_ba_response(tx_ba_t *tx, const uint8_t *body, int64_t now);
bool tx_ba_poll(tx_ba_t *tx, int64_t now);
bool tx_ba_stop(tx_ba_t *tx);
