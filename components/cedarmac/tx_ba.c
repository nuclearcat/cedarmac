// SPDX-License-Identifier: MIT
#include "tx_ba.h"
#include "dot11.h"
#include "tx_control.h"

enum { ADDBA_WAIT_MS = 200, ADDBA_RETRY_MS = 1000, ADDBA_ATTEMPTS = 3 };

tx_ba_t tx_ba_request(const tx_ba_t *tx, uint8_t tid, uint16_t seq, uint8_t *body, int64_t now)
{
    body[0] = 3;
    body[1] = 0;
    body[2] = tx->token == 255 ? 1 : tx->token + 1;
    put16(body + 3, (TX_BA_LIMIT << 6) | (tid << 2) | 2);
    put16(body + 5, 0);
    put16(body + 7, seq << 4);
    return (tx_ba_t){.state = BA_WAIT, .token = body[2],
                     .attempts = tx->attempts + 1, .last_ms = now};
}

bool tx_ba_stop(tx_ba_t *tx)
{
    if (tx->state != BA_WAIT && tx->state != BA_ACTIVE) {
        return false;
    }
    *tx = (tx_ba_t){.state = BA_STOPPED, .token = tx->token};
    return true;
}

bool tx_ba_response(tx_ba_t *tx, const uint8_t *body, int64_t now)
{
    if (tx->state != BA_WAIT || body[2] != tx->token) {
        return false;
    }
    uint16_t params = le16(body + 5);
    unsigned window = params >> 6;
    if (le16(body + 3)) {
        tx_ba_stop(tx); // Declined
    } else if (!(params & 2) || window < 2 || now - tx->last_ms >= ADDBA_WAIT_MS) {
        return tx_ba_stop(tx);
    } else {
        tx->state = BA_ACTIVE;
        tx->window = window < TX_BA_LIMIT ? window : TX_BA_LIMIT;
        tx->timeout_tu = le16(body + 7);
        tx->last_ms = now;
    }
    return false;
}

bool tx_ba_poll(tx_ba_t *tx, int64_t now)
{
    if (tx->state == BA_WAIT && now - tx->last_ms >= ADDBA_WAIT_MS) {
        // Ordinary traffic resumes immediately. Retry negotiation only
        // on silence, never after an explicit refusal.
        uint8_t attempts = tx->attempts;
        tx_ba_stop(tx);
        if (attempts < ADDBA_ATTEMPTS) {
            tx->state = BA_BACKOFF;
            tx->attempts = attempts;
            tx->last_ms = now;
        }
        return true;
    }
    if (tx->state == BA_BACKOFF && now - tx->last_ms >= ADDBA_RETRY_MS) {
        tx->state = BA_IDLE;
    } else if (tx->state == BA_ACTIVE && tx->timeout_tu &&
               now - tx->last_ms >= (tx->timeout_tu * 1024u + 999) / 1000u) {
        return tx_ba_stop(tx);
    }
    return false;
}
