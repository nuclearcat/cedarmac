// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "mac_dma.h"
#include "rx_window.h"

// The station advertises an 8191-byte A-MPDU limit. A single completion
// can occupy three of the ten internal RAM buffers.
enum { RX_POOL = 10, RX_BUFFER_SIZE = 3936, RX_PREFIX = 24, RX_MAX_PPDU = RX_PREFIX + 8192 };

// The largest ESP32 training field set is 612 bytes (HT40 with STBC).
// Only DMA assembly needs the extra space. Downstream frames retain
// their normal PPDU limit.
enum {
    RX_CSI_MAX = 612,
#ifdef CONFIG_CEDARMAC_CSI
    RX_DMA_MAX = RX_MAX_PPDU + RX_CSI_MAX,
#else
    RX_DMA_MAX = RX_MAX_PPDU,
#endif
};

typedef struct {
    mac_desc_t descriptors[RX_POOL];
    mac_desc_t *head, *tail;
} rx_queue_t;

void rx_queue_init(rx_queue_t *q, uint8_t storage[RX_POOL][RX_BUFFER_SIZE]);
// Re-arm the completed prefix as one batch. True means DMA consumed the
// entire list and needs a fresh base address.
bool rx_rearm(rx_queue_t *q, unsigned count);
// Resolve a hardware-reported address only against descriptors we own.
mac_desc_t *rx_successor(rx_queue_t *q, uintptr_t address);

// Zero means no complete PPDU. Recycle the returned number of descriptors
// even when a malformed completion has left *bytes NULL.
unsigned rx_collect(const mac_desc_t *first, uint8_t scratch[RX_DMA_MAX],
                    uint8_t **bytes, size_t *len);

typedef void (*rx_member_t)(rx_phy_t phy, const uint8_t *frame, size_t len, size_t stripped);
bool rx_unpack(const uint8_t *bytes, size_t len, rx_member_t deliver);
