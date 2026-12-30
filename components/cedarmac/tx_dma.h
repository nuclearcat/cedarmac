// SPDX-License-Identifier: MIT
#pragma once

#include "mac_dma.h"
#include "tx_control.h"
#include "wmac.h"

typedef enum {
    TXQ_CTRL, TXQ_DATA,
    TXQ_AP = WMAC_AP_INTERFACE ? 2 : TXQ_CTRL,
#ifdef CONFIG_CEDARMAC_ESPNOW
    TXQ_NOW = 2 + WMAC_AP_INTERFACE, TXQ_COUNT,
#else
    TXQ_COUNT = 2 + WMAC_AP_INTERFACE,
#endif
} tx_queue_t;

// Payloads are word aligned and include four bytes for hardware FCS.
// Reserve 32 spare bytes at the end, and TX_PREFIX bytes before each A-MPDU
// member. The MAC sends a 4-byte delimiter in its place.
enum { TX_TAILROOM = 32, TX_DELIMITER = 4 };
typedef struct {
    uint8_t *payload;
    size_t len;
    uint8_t rate;
} tx_frame_t;

typedef struct {
    mac_desc_t head[TXQ_COUNT];
    bool busy[TXQ_COUNT];
    tx_sequences_t seq;
#ifdef CONFIG_CEDARMAC_VIRTUAL_AP
    // Each recipient already owns its QoS counters in the AP client table.
    uint16_t virtual_legacy;
#endif
} tx_dma_t;

typedef struct {
    uint32_t done, errors;
} tx_events_t;

typedef struct {
    uint32_t pmd;
    bool collision, timeout;
    uint32_t ba_info, ba_low, ba_high;
    // cedarmac_time.h units. Valid only when timed is set.
    uint64_t sent, acked;
    bool timed;
} tx_completion_t;

// The radio task owns all state. A retry reuses the original payload,
// sequence and packet number, including individual retries from a burst.
bool tx_dma_start(wmac_t *mac, tx_dma_t *tx, tx_queue_t q, const tx_frame_t *frame,
                  const ht_link_t *link, unsigned attempt, uint32_t random);
// AP MPDUs share a single queue, in order. Select the peer's hardware
// slot explicitly since each destination has a different temporal key.
bool tx_dma_ap(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *frame,
               unsigned iface, unsigned key_slot, bool wide, unsigned attempt, uint32_t random);
// Pack completed frames into one DMA area. Leave headroom for the next
// delimiter and a full-sized frame before taking another queue entry.
typedef struct {
    size_t used, wire;
} tx_packing_t;
bool tx_dma_room(tx_packing_t *p, const tx_frame_t *last, const ht_link_t *link,
                 size_t capacity, size_t max_frame);
bool tx_dma_aggregate(wmac_t *mac, tx_dma_t *tx, mac_desc_t *tail, const tx_frame_t *frames,
                      unsigned count, const ht_link_t *link, bool retry, uint32_t random);
// All downlink members must belong to the same receiver, TID and key
// slot, and already carry consecutive per-client sequence numbers.
bool tx_dma_ap_aggregate(wmac_t *mac, tx_dma_t *tx, mac_desc_t *tail, const tx_frame_t *frames,
                         unsigned count, const ht_link_t *link, unsigned iface,
                         unsigned key_slot, uint32_t random);
tx_events_t tx_dma_events(wmac_t *mac);
tx_events_t tx_dma_ap_events(wmac_t *mac);
#ifdef CONFIG_CEDARMAC_ESPNOW
// The radio task arbitrates slot 3 between ESP-NOW and plain 802.11 frames.
bool tx_dma_raw(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *frame, unsigned iface,
                bool system_sequence, bool no_ack, unsigned attempt, uint32_t random);
enum { TX_NOW_RETRY_LIMIT = 6 };
bool tx_dma_now(wmac_t *mac, tx_dma_t *tx, const tx_frame_t *frame, unsigned iface,
                unsigned key_slot, unsigned attempt, uint32_t random);
tx_events_t tx_dma_now_events(wmac_t *mac);
#endif
// Consume each queue's bits once per snapshot, including stale interrupts.
// Returns true only for a queue that actually had a transmission in flight.
bool tx_dma_finish(wmac_t *mac, tx_dma_t *tx, tx_queue_t q, tx_events_t events,
                   tx_completion_t *result);
