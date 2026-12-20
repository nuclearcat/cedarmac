// SPDX-License-Identifier: MIT
#pragma once

#include "wmm.h"

// A single allocation moves from ESP-NETIF to the radio worker.
typedef struct net_packet {
#ifdef CONFIG_CEDARMAC_STA_WMM
    struct net_packet *next;
#endif
    size_t length;
    uint8_t bytes[];
} net_packet_t;

#ifdef CONFIG_CEDARMAC_STA_WMM
// Only the radio task accesses these FIFOs. Capacity is shared with
// the submission queue, so classifying a frame never frees a slot.
typedef struct {
    net_packet_t *head[WMM_AC_COUNT], *tail[WMM_AC_COUNT];
    uint8_t served[WMM_AC_COUNT];
    unsigned count;
} traffic_t;

void traffic_put(traffic_t *q, net_packet_t *p, const wmm_edca_t *edca);
// Borrow the next packet until the worker changes the queue.
net_packet_t *traffic_peek(traffic_t *q);
// A negative tid accepts any frame. A burst may only extend its own TID.
net_packet_t *traffic_take(traffic_t *q, const wmm_edca_t *edca, int tid);
#endif
