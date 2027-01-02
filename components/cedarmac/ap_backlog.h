// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "traffic.h"

// Frames waiting between ESP-NETIF and the SoftAP's short per-client queues.
// A client that is slow to drain must not hold frames for the others, or
// take every buffer. One busy destination can use AP_BACKLOG_ONE frames.
// The remainder stays available to destinations with less waiting.
enum { AP_BACKLOG_ONE = 12, AP_BACKLOG_TOTAL = 18 };

typedef enum { AP_OFFER_DONE, AP_OFFER_WAIT } ap_offer_t;
typedef ap_offer_t (*ap_offer_fn)(void *ctx, const net_packet_t *packet);

typedef struct {
    // Admission. The caller serializes admit() and release().
    struct {
        uint8_t mac[6], count;
    } share[AP_BACKLOG_TOTAL];
    unsigned used;
    // Only the radio task accesses the held frames, oldest first.
    net_packet_t *held[AP_BACKLOG_TOTAL];
    unsigned count;
} ap_backlog_t;

bool ap_backlog_admit(ap_backlog_t *b, const uint8_t dest[6]);
void ap_backlog_release(ap_backlog_t *b, const uint8_t dest[6]);
// Offer each frame in order. After a destination has to wait, keep its later
// frames too and continue with other destinations. Finished frames move to
// done[], which holds AP_BACKLOG_TOTAL entries. Returns their number.
unsigned ap_backlog_offer(ap_backlog_t *b, ap_offer_fn offer, void *ctx, net_packet_t **done);
