// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "mac_dma.h"
#include "rx_window.h"
#include "wmac_layout.h"

// Two full MTUs fit in a slot. Only a station-only build can opt
// into fewer slots. The largest accepted frame stays the same.
enum {
#ifdef CONFIG_CEDARMAC_RX_BUFFERS
    RX_POOL = CONFIG_CEDARMAC_RX_BUFFERS,
#else
    RX_POOL = 10,
#endif
#if defined(WMAC_LAYOUT_S3)
    RX_PREFIX = 44, RX_CSI_LENGTH = 29,
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
    RX_PREFIX = 32, RX_CSI_LENGTH = 25,
#else
    RX_PREFIX = 24, RX_CSI_LENGTH = 21,
#endif
    RX_MAX_PPDU = RX_PREFIX + 8192,
#ifdef CONFIG_CEDARMAC_WDS
    RX_BUFFER_SIZE = RX_PREFIX + 2 * 1560,
#else
    RX_BUFFER_SIZE = RX_PREFIX + 3112,
#endif
};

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

enum { RX_ARENA_SIZE = RX_POOL * RX_BUFFER_SIZE };
_Static_assert(RX_BUFFER_SIZE <= DMA_CAPACITY_MASK && RX_BUFFER_SIZE % 4 == 0,
               "RX descriptors require a word-aligned 12-bit capacity");
enum { RX_MAX_SLOTS = (RX_DMA_MAX + RX_BUFFER_SIZE - 1) / RX_BUFFER_SIZE };
#ifdef CONFIG_CEDARMAC_STA_ONLY
_Static_assert(RX_POOL >= RX_MAX_SLOTS + 1,
               "Station RX needs a maximum completion and a spare descriptor");
#else
_Static_assert(RX_POOL >= 3 * RX_MAX_SLOTS,
               "RX ring must hold three maximum completions");
#endif

typedef struct {
    mac_desc_t descriptors[RX_POOL];
    mac_desc_t *head, *tail;
    // Only the first RX_ARENA_SIZE bytes are handed to DMA. The tail
    // holds the part of a completion that wrapped to descriptor zero.
    _Alignas(4) uint8_t data[RX_ARENA_SIZE + RX_DMA_MAX - RX_BUFFER_SIZE];
} rx_queue_t;

// Signal power in dBm from the first byte of the receive vector.
static inline int rx_dbm(const uint8_t *vector)
{
#ifndef WMAC_LAYOUT_ESP32
    return (int8_t)vector[0];
#else
    return (int)vector[0] - 96;
#endif
}

void rx_queue_init(rx_queue_t *q);
// Re-arm the completed prefix as one batch. True means DMA consumed the
// entire list and needs a fresh base address.
bool rx_rearm(rx_queue_t *q, unsigned count);
// Resolve a hardware-reported address only against descriptors we own.
mac_desc_t *rx_successor(rx_queue_t *q, uintptr_t address);

// Zero means no complete PPDU. Recycle the returned number of descriptors
// even when a malformed completion has left *bytes NULL.
// The returned view is valid until the descriptors are rearmed.
unsigned rx_collect(rx_queue_t *q, uint8_t **bytes, size_t *len);

typedef void (*rx_member_t)(rx_phy_t phy, const uint8_t *frame, size_t len, size_t stripped);
bool rx_unpack(const uint8_t *bytes, size_t len, rx_member_t deliver);
