// SPDX-License-Identifier: MIT
#include "traffic.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static net_packet_t *make(unsigned tid, unsigned id)
{
    net_packet_t *p = calloc(1, sizeof(*p) + 54);
    assert(p);
    p->length = 54;
    p->bytes[0] = id;
    p->bytes[12] = 8;
    p->bytes[14] = 0x45;
    p->bytes[15] = tid << 5;
    return p;
}

static void take(traffic_t *q, const wmm_edca_t *edca, int tid, unsigned id)
{
    net_packet_t *p = traffic_take(q, edca, tid);
    assert(p && p->bytes[0] == id);
    free(p);
}

int main(void)
{
    traffic_t q = {0};
    wmm_edca_t edca[WMM_AC_COUNT] = {{7, 4, 10}, {3, 4, 10}, {2, 3, 4}, {2, 2, 3}};
    for (unsigned i = 0; i < 8; ++i) {
        traffic_put(&q, make(i, i), edca);
    }
    // A TID 0 aggregate must yield to the next higher priority frame,
    // including when its peer shares the same access category.
    assert(q.count == 8 && !traffic_take(&q, edca, 0));
    assert(traffic_peek(&q)->bytes[0] == 6 && traffic_peek(&q)->bytes[0] == 6 && q.count == 8);
    unsigned order[] = {6, 7, 4, 5, 0, 3, 1, 2};
    for (unsigned i = 0; i < 8; ++i) {
        if (order[i] == 3) {
            assert(!traffic_take(&q, edca, 0));
        }
        take(&q, edca, order[i], order[i]);
    }
    assert(!q.count && !traffic_take(&q, edca, -1));
    puts("PASS  Eight TIDs, per-category FIFO and no mixed-TID station aggregates");

    // Keep all four classes backlogged over 100 complete rounds.
    unsigned tid[] = {1, 0, 4, 6};
    for (unsigned i = 0; i < 4; ++i) {
        traffic_put(&q, make(tid[i], i), edca);
    }
    for (unsigned round = 0; round < 100; ++round) {
        for (int ac = 3; ac >= 0; --ac) {
            for (unsigned i = 0; i < (1u << ac); ++i) {
                take(&q, edca, -1, ac);
                traffic_put(&q, make(tid[ac], ac), edca);
                assert(q.count == 4);
            }
        }
    }
    for (int ac = 3; ac >= 0; --ac) {
        take(&q, edca, -1, ac);
        assert(!q.head[ac] && !q.tail[ac]);
    }
    puts("PASS  Weighted station service preserves background turns under continuous load");

    traffic_put(&q, make(0, 10), edca);
    edca[WMM_VOICE].aifsn = 0;
    traffic_put(&q, make(7, 11), edca);
    take(&q, edca, 0, 10);
    take(&q, edca, 0, 11);
    traffic_put(&q, make(1, 12), NULL);
    traffic_put(&q, make(6, 13), NULL);
    take(&q, NULL, -1, 12);
    take(&q, NULL, -1, 13);
    assert(!q.count);
    puts("PASS  Unavailable categories fall back to best effort and legacy traffic stays FIFO");
}
