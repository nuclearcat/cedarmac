// SPDX-License-Identifier: MIT
#include "ap_backlog.h"
#include <string.h>

bool ap_backlog_admit(ap_backlog_t *b, const uint8_t dest[6])
{
    unsigned slot = AP_BACKLOG_TOTAL;
    for (unsigned i = 0; i < AP_BACKLOG_TOTAL; ++i) {
        if (!b->share[i].count) {
            if (slot == AP_BACKLOG_TOTAL) {
                slot = i;
            }
        } else if (!memcmp(b->share[i].mac, dest, 6)) {
            slot = i;
            break;
        }
    }
    if (slot == AP_BACKLOG_TOTAL) {
        return false;
    }
    // Twice the free space limits a lone destination to two thirds of the
    // buffers. Keep the last one for a destination with nothing waiting.
    unsigned room = AP_BACKLOG_TOTAL - b->used, held = b->share[slot].count;
    if (!room || (held && (room == 1 || held >= 2 * room))) {
        return false;
    }
    memcpy(b->share[slot].mac, dest, 6);
    ++b->share[slot].count;
    ++b->used;
    return true;
}

void ap_backlog_release(ap_backlog_t *b, const uint8_t dest[6])
{
    for (unsigned i = 0; i < AP_BACKLOG_TOTAL; ++i) {
        if (b->share[i].count && !memcmp(b->share[i].mac, dest, 6)) {
            --b->share[i].count;
            --b->used;
            return;
        }
    }
}

unsigned ap_backlog_offer(ap_backlog_t *b, ap_offer_fn offer, void *ctx, net_packet_t **done)
{
    unsigned kept = 0, finished = 0;
    for (unsigned i = 0; i < b->count; ++i) {
        net_packet_t *p = b->held[i];
        bool wait = false;
        for (unsigned j = 0; j < kept && !wait; ++j) {
            wait = !memcmp(b->held[j]->bytes, p->bytes, 6);
        }
        if (wait || offer(ctx, p) == AP_OFFER_WAIT) {
            b->held[kept++] = p;
        } else {
            done[finished++] = p;
        }
    }
    b->count = kept;
    return finished;
}
