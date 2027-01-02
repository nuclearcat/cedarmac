// SPDX-License-Identifier: MIT
// A slow SoftAP client must not delay or starve the others.
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ap_backlog.h"

static ap_backlog_t b;
static unsigned room[256], order[256], sent;  // By the last MAC byte.

static net_packet_t *make(uint8_t dest, uint8_t n)
{
    net_packet_t *p = calloc(1, sizeof(*p) + 14);
    p->length = 14;
    memcpy(p->bytes, (uint8_t[6]){2, 0, 0, 0, 0, dest}, 6);
    p->bytes[13] = n;
    return p;
}

static bool submit(uint8_t dest, uint8_t n)
{
    net_packet_t *p = make(dest, n);
    if (!ap_backlog_admit(&b, p->bytes)) {
        free(p);
        return false;
    }
    assert(b.count < AP_BACKLOG_TOTAL);
    b.held[b.count++] = p;
    return true;
}

static ap_offer_t offer(void *ctx, const net_packet_t *p)
{
    uint8_t dest = p->bytes[5];
    assert(ctx == &b);
    if (!room[dest]) {
        return AP_OFFER_WAIT;
    }
    --room[dest];
    assert(p->bytes[13] == order[dest]++);  // Never reorder one client.
    ++sent;
    return AP_OFFER_DONE;
}

static unsigned drain(void)
{
    net_packet_t *done[AP_BACKLOG_TOTAL];
    unsigned n = ap_backlog_offer(&b, offer, &b, done);
    for (unsigned i = 0; i < n; ++i) {
        ap_backlog_release(&b, done[i]->bytes);
        free(done[i]);
    }
    return n;
}

int main(void)
{
    // A lone client keeps its full depth, then the sender sees NO_MEM.
    for (unsigned i = 0; i < AP_BACKLOG_ONE; ++i) {
        assert(submit(1, i));
    }
    assert(!submit(1, 99) && b.used == AP_BACKLOG_ONE);
    // The stalled client is at the head. Another still gets in and through.
    for (unsigned i = 0; i < 4; ++i) {
        assert(submit(2, i));
    }
    assert(submit(3, 0) && !submit(1, 99));
    room[2] = 2;
    room[3] = 1;
    assert(drain() == 3 && order[2] == 2 && order[3] == 1 && !order[1]);
    // Its remaining frames follow in order as space appears.
    room[2] = 4;
    room[1] = 1;
    assert(drain() == 3 && order[2] == 4 && order[1] == 1);
    assert(b.count == AP_BACKLOG_ONE - 1 && b.used == b.count);
    room[1] = 100;
    assert(drain() == AP_BACKLOG_ONE - 1 && !b.count && !b.used);
    // Several stalled clients together still leave a place for a new one.
    memset(order, 0, sizeof(order));
    memset(room, 0, sizeof(room));
    for (unsigned c = 1; c <= 3; ++c) {
        for (unsigned i = 0; submit(c, i); ++i) {
        }
    }
    assert(b.used < AP_BACKLOG_TOTAL && submit(4, 0));
    room[4] = 1;
    assert(drain() == 1 && order[4] == 1);
    room[1] = room[2] = room[3] = 100;
    drain();
    assert(!b.count && !b.used && sent);
    for (unsigned i = 0; i < AP_BACKLOG_TOTAL; ++i) {
        assert(!b.share[i].count);
    }
    puts("PASS  SoftAP backlog isolates slow clients and keeps each client's order");
}
