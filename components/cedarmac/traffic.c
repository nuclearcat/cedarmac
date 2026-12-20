// SPDX-License-Identifier: MIT
#include "traffic.h"
#include <string.h>

void traffic_put(traffic_t *q, net_packet_t *p, const wmm_edca_t *edca)
{
    wmm_ac_t ac = wmm_class(wmm_uplink(edca, p->bytes, p->length));
    p->next = NULL;
    if (q->tail[ac]) {
        q->tail[ac]->next = p;
    } else {
        q->head[ac] = p;
    }
    q->tail[ac] = p;
    ++q->count;
}

static int next_class(traffic_t *q)
{
    // Prefer voice, video, best effort, then background. In a saturated
    // queue reserve a turn for each class every 8 + 4 + 2 + 1 frames.
    // A fresh round begins as soon as no queued class has credit left.
    while (q->count) {
        for (int ac = WMM_VOICE; ac >= 0; --ac) {
            net_packet_t *p = q->head[ac];
            if (!p || q->served[ac] >= (1u << ac)) {
                continue;
            }
            return ac;
        }
        memset(q->served, 0, sizeof(q->served));
    }
    return -1;
}

net_packet_t *traffic_peek(traffic_t *q)
{
    int ac = next_class(q);
    return ac < 0 ? NULL : q->head[ac];
}

net_packet_t *traffic_take(traffic_t *q, const wmm_edca_t *edca, int tid)
{
    int ac = next_class(q);
    if (ac < 0) {
        return NULL;
    }
    net_packet_t *p = q->head[ac];
    // Check the current admission requirements before extending a burst.
    if (tid >= 0 && wmm_uplink(edca, p->bytes, p->length) != tid) {
        return NULL;
    }
    q->head[ac] = p->next;
    if (!q->head[ac]) {
        q->tail[ac] = NULL;
    }
    ++q->served[ac];
    if (!--q->count) {
        memset(q->served, 0, sizeof(q->served));
    }
    return p;
}
